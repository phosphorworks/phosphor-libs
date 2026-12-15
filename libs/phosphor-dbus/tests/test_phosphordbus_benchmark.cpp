// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorDBus/Client.h>
#include <PhosphorDBus/ObjectManager.h>
#include <PhosphorDBus/SingleInstanceService.h>

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QObject>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

using namespace PhosphorDBus;

using ManagedObjectMap = QMap<QDBusObjectPath, InterfaceMap>;
Q_DECLARE_METATYPE(InterfaceMap)
Q_DECLARE_METATYPE(ManagedObjectMap)

namespace {

constexpr auto kBenchService = "org.phosphor_works.Bench.ObjectManager";

class BenchObjectManagerServer : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.DBus.ObjectManager")

public:
    explicit BenchObjectManagerServer(QObject* parent = nullptr)
        : QObject(parent)
    {
    }

    ManagedObjectMap objects;

public Q_SLOTS:
    ManagedObjectMap GetManagedObjects() const
    {
        return objects;
    }

Q_SIGNALS:
    void InterfacesAdded(const QDBusObjectPath& path, InterfaceMap interfaces);
    void InterfacesRemoved(const QDBusObjectPath& path, QStringList interfaces);
};

} // namespace

class PhosphorDBusBenchmarkTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        qDBusRegisterMetaType<InterfaceMap>();
        qDBusRegisterMetaType<ManagedObjectMap>();
    }

    void singleInstanceIdsForAppIdBurst()
    {
        const QString appId = QStringLiteral("org.phosphor_works.my-sample-app.v2");
        QBENCHMARK {
            qsizetype totalLen = 0;
            for (int i = 0; i < 20000; ++i) {
                const SingleInstanceIds ids = SingleInstanceIds::forAppId(appId);
                totalLen += ids.objectPath.size();
            }
            QVERIFY(totalLen > 0);
        }
    }

    void clientCreateCallNoArgsBurst()
    {
        const Client client(QDBusConnection::sessionBus(), QStringLiteral("org.example.Service"),
                            QStringLiteral("/example/Object"));
        const QString iface = QStringLiteral("org.example.Interface");
        const QString method = QStringLiteral("Ping");
        QBENCHMARK {
            int count = 0;
            for (int i = 0; i < 10000; ++i) {
                const QDBusMessage msg = client.createCall(iface, method);
                count += (msg.type() == QDBusMessage::MethodCallMessage) ? 1 : 0;
            }
            QCOMPARE(count, 10000);
        }
    }

    void clientCreateCallWithArgsBurst()
    {
        const Client client(QDBusConnection::sessionBus(), QStringLiteral("org.example.Service"),
                            QStringLiteral("/example/Object"));
        const QString iface = QStringLiteral("org.example.Interface");
        const QString method = QStringLiteral("Update");
        const QVariantList args{42, QStringLiteral("payload")};
        QBENCHMARK {
            int count = 0;
            for (int i = 0; i < 10000; ++i) {
                const QDBusMessage msg = client.createCall(iface, method, args);
                count += msg.arguments().size();
            }
            QCOMPARE(count, 20000);
        }
    }

    void objectManagerInitialWalkBurst()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected()) {
            QSKIP("no session bus available");
        }
        if (!bus.registerService(QLatin1String(kBenchService))) {
            QSKIP("could not own the benchmark service name");
        }
        const auto unregService = qScopeGuard([&bus]() {
            bus.unregisterService(QLatin1String(kBenchService));
        });

        BenchObjectManagerServer server;
        for (int i = 0; i < 24; ++i) {
            InterfaceMap ifaces;
            ifaces.insert(QStringLiteral("org.example.Device1"),
                          QVariantMap{{QStringLiteral("Name"), QStringLiteral("dev-%1").arg(i)},
                                      {QStringLiteral("Connected"), (i % 2) == 0}});
            ifaces.insert(QStringLiteral("org.example.Battery1"), QVariantMap{{QStringLiteral("Percentage"), 85}});
            server.objects.insert(QDBusObjectPath(QStringLiteral("/org/example/dev_%1").arg(i)), ifaces);
        }
        QVERIFY(bus.registerObject(QStringLiteral("/"), &server,
                                   QDBusConnection::ExportAdaptors | QDBusConnection::ExportAllContents));
        const auto unregObj = qScopeGuard([&bus]() {
            bus.unregisterObject(QStringLiteral("/"));
        });

        QBENCHMARK {
            ObjectManager om(bus, QLatin1String(kBenchService), QStringLiteral("/"));
            QSignalSpy addedSpy(&om, &ObjectManager::interfacesAdded);
            QSignalSpy readySpy(&om, &ObjectManager::ready);
            QVERIFY(readySpy.wait(3000));
            QCOMPARE(addedSpy.count(), 24);
        }
    }
};

QTEST_GUILESS_MAIN(PhosphorDBusBenchmarkTest)
#include "test_phosphordbus_benchmark.moc"
