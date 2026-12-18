// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorDBus/ObjectManager.h>

#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

#include <memory>

using PhosphorDBus::InterfaceMap;
using PhosphorDBus::ObjectManager;

// The `a{oa{sa{sv}}}` GetManagedObjects payload. Registered as a D-Bus metatype
// on the *server* side only — the observer under test hand-demarshals, so it
// needs no registration. QString / QVariantMap / QDBusObjectPath already carry
// QDBusArgument operators, and Qt synthesises them for the nested QMaps.
using ManagedObjectMap = QMap<QDBusObjectPath, InterfaceMap>;
Q_DECLARE_METATYPE(InterfaceMap)
Q_DECLARE_METATYPE(ManagedObjectMap)

namespace {
constexpr auto kService = "org.phosphor_works.Test.ObjectManager";

InterfaceMap makeInterfaces(const QString& iface, const QString& nameKey, const QString& nameValue)
{
    InterfaceMap interfaces;
    interfaces.insert(iface, QVariantMap{{nameKey, nameValue}});
    return interfaces;
}
} // namespace

// In-process fake that exports org.freedesktop.DBus.ObjectManager so the
// observer can be exercised over a real session bus without any daemon.
class FakeObjectManager : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.DBus.ObjectManager")

public:
    explicit FakeObjectManager(QObject* parent = nullptr)
        : QObject(parent)
    {
    }

    ManagedObjectMap objects;

    void emitInterfacesAdded(const QString& path, const InterfaceMap& interfaces)
    {
        Q_EMIT InterfacesAdded(QDBusObjectPath(path), interfaces);
    }
    void emitInterfacesRemoved(const QString& path, const QStringList& interfaces)
    {
        Q_EMIT InterfacesRemoved(QDBusObjectPath(path), interfaces);
    }

public Q_SLOTS:
    ManagedObjectMap GetManagedObjects() const
    {
        return objects;
    }

Q_SIGNALS:
    void InterfacesAdded(const QDBusObjectPath& path, InterfaceMap interfaces);
    void InterfacesRemoved(const QDBusObjectPath& path, QStringList interfaces);
};

class TestPhosphorDBusObjectManager : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        qDBusRegisterMetaType<InterfaceMap>();
        qDBusRegisterMetaType<ManagedObjectMap>();
    }

    void testAccessorsRetainConstruction()
    {
        // Accessors are pure state and need no live peer.
        ObjectManager om(QDBusConnection::sessionBus(), QStringLiteral("org.example.Svc"), QStringLiteral("/example"));
        QCOMPARE(om.service(), QStringLiteral("org.example.Svc"));
        QCOMPARE(om.rootPath(), QStringLiteral("/example"));
    }

    void testNotReadyBeforeEventLoopSpins()
    {
        // The initial GetManagedObjects is async; until the event loop runs the
        // reply cannot have landed, so the observer is never ready synchronously.
        ObjectManager om(QDBusConnection::sessionBus(), QStringLiteral("org.example.Svc"), QStringLiteral("/example"));
        QVERIFY(!om.isReady());
    }

    void testInitialWalkAndIncrementalSignals()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected())
            QSKIP("no session bus available");
        if (!bus.registerService(QLatin1String(kService)))
            QSKIP("could not own the test service name");

        FakeObjectManager fake;
        fake.objects.insert(
            QDBusObjectPath(QStringLiteral("/org/test/adapter")),
            makeInterfaces(QStringLiteral("org.test.Adapter1"), QStringLiteral("Name"), QStringLiteral("hci-test")));
        QVERIFY(bus.registerObject(QStringLiteral("/"), &fake,
                                   QDBusConnection::ExportAdaptors | QDBusConnection::ExportAllContents));

        ObjectManager om(bus, QLatin1String(kService), QStringLiteral("/"));
        QSignalSpy addedSpy(&om, &ObjectManager::interfacesAdded);
        QSignalSpy removedSpy(&om, &ObjectManager::interfacesRemoved);
        QSignalSpy readySpy(&om, &ObjectManager::ready);

        // The initial GetManagedObjects walk surfaces the seeded object, then
        // fires ready exactly once.
        QVERIFY(readySpy.wait(3000));
        QCOMPARE(readySpy.count(), 1);
        QVERIFY(om.isReady());
        QCOMPARE(addedSpy.count(), 1);
        QCOMPARE(addedSpy.at(0).at(0).toString(), QStringLiteral("/org/test/adapter"));
        const auto initialIfaces = addedSpy.at(0).at(1).value<InterfaceMap>();
        QVERIFY(initialIfaces.contains(QStringLiteral("org.test.Adapter1")));
        QCOMPARE(initialIfaces.value(QStringLiteral("org.test.Adapter1")).value(QStringLiteral("Name")).toString(),
                 QStringLiteral("hci-test"));

        // A device appearing after the walk arrives as an incremental add.
        fake.emitInterfacesAdded(QStringLiteral("/org/test/adapter/dev_AA"),
                                 makeInterfaces(QStringLiteral("org.test.Device1"), QStringLiteral("Address"),
                                                QStringLiteral("AA:BB:CC:DD:EE:FF")));
        QVERIFY(addedSpy.wait(3000));
        QCOMPARE(addedSpy.count(), 2);
        QCOMPARE(addedSpy.at(1).at(0).toString(), QStringLiteral("/org/test/adapter/dev_AA"));
        const auto deviceIfaces = addedSpy.at(1).at(1).value<InterfaceMap>();
        QVERIFY(deviceIfaces.contains(QStringLiteral("org.test.Device1")));

        // Removal surfaces the path + the interface-name list.
        fake.emitInterfacesRemoved(QStringLiteral("/org/test/adapter/dev_AA"), {QStringLiteral("org.test.Device1")});
        QVERIFY(removedSpy.wait(3000));
        QCOMPARE(removedSpy.count(), 1);
        QCOMPARE(removedSpy.at(0).at(0).toString(), QStringLiteral("/org/test/adapter/dev_AA"));
        QCOMPARE(removedSpy.at(0).at(1).toStringList(), QStringList{QStringLiteral("org.test.Device1")});

        bus.unregisterObject(QStringLiteral("/"));
        bus.unregisterService(QLatin1String(kService));
    }

    void testMultipleObserversShareSignalDeliverySafely()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected())
            QSKIP("no session bus available");
        if (!bus.registerService(QLatin1String(kService)))
            QSKIP("could not own the test service name");
        const auto serviceCleanup = qScopeGuard([&bus]() {
            bus.unregisterService(QLatin1String(kService));
        });

        FakeObjectManager fake;
        QVERIFY(bus.registerObject(QStringLiteral("/"), &fake,
                                   QDBusConnection::ExportAdaptors | QDBusConnection::ExportAllContents));
        const auto objectCleanup = qScopeGuard([&bus]() {
            bus.unregisterObject(QStringLiteral("/"));
        });

        // Two observers on the same (bus, service, rootPath) must both receive
        // InterfacesAdded and InterfacesRemoved without exhausting a shared
        // QDBusArgument cursor.
        auto om1 = std::make_unique<ObjectManager>(bus, QLatin1String(kService), QStringLiteral("/"));
        auto om2 = std::make_unique<ObjectManager>(bus, QLatin1String(kService), QStringLiteral("/"));
        QSignalSpy ready1(om1.get(), &ObjectManager::ready);
        QSignalSpy ready2(om2.get(), &ObjectManager::ready);
        QSignalSpy added1(om1.get(), &ObjectManager::interfacesAdded);
        QSignalSpy added2(om2.get(), &ObjectManager::interfacesAdded);
        QSignalSpy removed1(om1.get(), &ObjectManager::interfacesRemoved);
        QSignalSpy removed2(om2.get(), &ObjectManager::interfacesRemoved);

        QTRY_COMPARE(ready1.count(), 1);
        QTRY_COMPARE(ready2.count(), 1);

        fake.emitInterfacesAdded(
            QStringLiteral("/org/test/adapter/dev_BB"),
            makeInterfaces(QStringLiteral("org.test.Device1"), QStringLiteral("Name"), QStringLiteral("Headphones")));
        QTRY_COMPARE(added1.count(), 1);
        QTRY_COMPARE(added2.count(), 1);
        QCOMPARE(added1.at(0).at(0).toString(), QStringLiteral("/org/test/adapter/dev_BB"));
        QCOMPARE(added2.at(0).at(0).toString(), QStringLiteral("/org/test/adapter/dev_BB"));
        QCOMPARE(added1.at(0)
                     .at(1)
                     .value<InterfaceMap>()
                     .value(QStringLiteral("org.test.Device1"))
                     .value(QStringLiteral("Name"))
                     .toString(),
                 QStringLiteral("Headphones"));
        QCOMPARE(added2.at(0)
                     .at(1)
                     .value<InterfaceMap>()
                     .value(QStringLiteral("org.test.Device1"))
                     .value(QStringLiteral("Name"))
                     .toString(),
                 QStringLiteral("Headphones"));

        fake.emitInterfacesRemoved(QStringLiteral("/org/test/adapter/dev_BB"), {QStringLiteral("org.test.Device1")});
        QTRY_COMPARE(removed1.count(), 1);
        QTRY_COMPARE(removed2.count(), 1);
        QCOMPARE(removed1.at(0).at(1).toStringList(), QStringList{QStringLiteral("org.test.Device1")});
        QCOMPARE(removed2.at(0).at(1).toStringList(), QStringList{QStringLiteral("org.test.Device1")});

        // Partial teardown: destroying om1 leaves om2 receiving signals through the shared hub.
        om1.reset();
        fake.emitInterfacesAdded(
            QStringLiteral("/org/test/adapter/dev_CC"),
            makeInterfaces(QStringLiteral("org.test.Device1"), QStringLiteral("Name"), QStringLiteral("Mouse")));
        QTRY_COMPARE(added2.count(), 2);
        QCOMPARE(added2.at(1).at(0).toString(), QStringLiteral("/org/test/adapter/dev_CC"));

        // Hub re-acquisition after all observers destroy must subscribe cleanly again.
        om2.reset();
        auto om3 = std::make_unique<ObjectManager>(bus, QLatin1String(kService), QStringLiteral("/"));
        QSignalSpy ready3(om3.get(), &ObjectManager::ready);
        QSignalSpy added3(om3.get(), &ObjectManager::interfacesAdded);
        QTRY_COMPARE(ready3.count(), 1);

        // Sole-observer self-destruction inside interfacesAdded must keep the hub alive until emit returns.
        QString destroyedPath;
        QObject::connect(om3.get(), &ObjectManager::interfacesAdded, this,
                         [&om3, &destroyedPath](const QString& path, const InterfaceMap&) {
                             destroyedPath = path;
                             om3.reset();
                         });
        fake.emitInterfacesAdded(
            QStringLiteral("/org/test/adapter/dev_DD"),
            makeInterfaces(QStringLiteral("org.test.Device1"), QStringLiteral("Name"), QStringLiteral("Gamepad")));
        QTRY_VERIFY(!om3);
        QCOMPARE(destroyedPath, QStringLiteral("/org/test/adapter/dev_DD"));
        QCOMPARE(added3.count(), 1);
    }

    void testErrorReplyStillFiresReady()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected())
            QSKIP("no session bus available");

        // No peer owns this name, so GetManagedObjects errors out; ready must
        // still fire so a consumer waiting on the initial snapshot is not stuck.
        ObjectManager om(bus, QStringLiteral("org.phosphor_works.Test.AbsentService"), QStringLiteral("/"));
        QSignalSpy addedSpy(&om, &ObjectManager::interfacesAdded);
        QSignalSpy readySpy(&om, &ObjectManager::ready);

        QVERIFY(readySpy.wait(3000));
        QCOMPARE(readySpy.count(), 1);
        QVERIFY(om.isReady());
        QCOMPARE(addedSpy.count(), 0);
    }

    void testInertWhenBusDisconnected()
    {
        // A disconnected bus: the observer issues no call, never becomes ready,
        // and surfaces nothing — it must not crash or hang.
        QDBusConnection bad = QDBusConnection::connectToBus(QStringLiteral("unix:path=/phosphor-nonexistent-bus"),
                                                            QStringLiteral("phosphor-om-inert"));
        QVERIFY(!bad.isConnected());
        ObjectManager om(bad, QStringLiteral("org.example.Svc"), QStringLiteral("/"));
        QSignalSpy readySpy(&om, &ObjectManager::ready);
        QSignalSpy addedSpy(&om, &ObjectManager::interfacesAdded);
        QTest::qWait(200);
        QVERIFY(!om.isReady());
        QCOMPARE(readySpy.count(), 0);
        QCOMPARE(addedSpy.count(), 0);
        QDBusConnection::disconnectFromBus(QStringLiteral("phosphor-om-inert"));
    }
};

QTEST_GUILESS_MAIN(TestPhosphorDBusObjectManager)
#include "test_phosphordbus_objectmanager.moc"
