// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorDBus/SingleInstanceService.h>

#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QMutex>
#include <QMutexLocker>
#include <QScopeGuard>
#include <QTest>
#include <QThread>

#include <memory>

using namespace PhosphorDBus;

namespace {

const QString AppId = QStringLiteral("org.example.SingleInstanceTest");

/// The D-Bus contract of the test's running instance.
class InstanceAdaptor : public QDBusAbstractAdaptor
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.example.SingleInstanceTest")
public:
    explicit InstanceAdaptor(QObject* parent)
        : QDBusAbstractAdaptor(parent)
    {
    }

    QString lastRequest() const
    {
        const QMutexLocker lock(&m_mutex);
        return m_lastRequest;
    }

public Q_SLOTS:
    void activate(const QString& request)
    {
        const QMutexLocker lock(&m_mutex);
        m_lastRequest = request;
    }

private:
    mutable QMutex m_mutex;
    QString m_lastRequest;
};

/// A second connection to the test's session bus, as another process has.
QDBusConnection otherConnection(const QString& name)
{
    return QDBusConnection::connectToBus(QDBusConnection::SessionBus, name);
}

} // namespace

class TestSingleInstanceService : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY2(QDBusConnection::sessionBus().isConnected(), "the test needs its private session bus");
    }

    void theIdsOfAnAppFollowTheFreedesktopConvention()
    {
        QCOMPARE(SingleInstanceIds::forAppId(QStringLiteral("org.example.App")),
                 (SingleInstanceIds{QStringLiteral("org.example.App"), QStringLiteral("/org/example/App"),
                                    QStringLiteral("org.example.App")}));
        // A '-' is valid in a bus name but not in an object path.
        QCOMPARE(SingleInstanceIds::forAppId(QStringLiteral("org.example.my-app")).objectPath,
                 QStringLiteral("/org/example/my_app"));
    }

    void aClaimHoldsTheNameAndTheObjectUntilTheServiceGoes()
    {
        const SingleInstanceIds ids = SingleInstanceIds::forAppId(AppId);
        QDBusConnection observer = otherConnection(QStringLiteral("observer-claim"));
        QObject exported;
        new InstanceAdaptor(&exported);
        {
            SingleInstanceService service(ids, &exported);
            QVERIFY(!service.isClaimed());
            QVERIFY(!SingleInstanceService::isRunning(ids, observer));

            QVERIFY(service.claim());
            QVERIFY(service.isClaimed());
            QVERIFY(service.claim());
            QVERIFY(SingleInstanceService::isRunning(ids, observer));
            QCOMPARE(QDBusConnection::sessionBus().objectRegisteredAt(ids.objectPath), &exported);
        }
        QVERIFY(!SingleInstanceService::isRunning(ids, observer));
        QCOMPARE(QDBusConnection::sessionBus().objectRegisteredAt(ids.objectPath), nullptr);
        QDBusConnection::disconnectFromBus(QStringLiteral("observer-claim"));
    }

    void aSecondInstanceCannotClaimTheName()
    {
        const SingleInstanceIds ids = SingleInstanceIds::forAppId(AppId);
        QObject first;
        QObject second;
        SingleInstanceService running(ids, &first);
        QVERIFY(running.claim());

        QDBusConnection other = otherConnection(QStringLiteral("second-instance"));
        SingleInstanceService late(ids, &second, other);
        QVERIFY(!late.claim());
        QVERIFY(!late.isClaimed());
        QCOMPARE(other.objectRegisteredAt(ids.objectPath), nullptr);
        QDBusConnection::disconnectFromBus(QStringLiteral("second-instance"));
    }

    void aFailedExportReleasesTheName()
    {
        const SingleInstanceIds ids = SingleInstanceIds::forAppId(AppId);
        QDBusConnection connection = otherConnection(QStringLiteral("failed-export"));
        QObject squatter;
        QVERIFY(connection.registerObject(ids.objectPath, &squatter));
        QObject exported;
        {
            SingleInstanceService service(ids, &exported, connection);
            QVERIFY(!service.claim());
            QVERIFY(!service.isClaimed());
            // The bus never has the name without the object behind it.
            QVERIFY(!SingleInstanceService::isRunning(ids));
        }
        // The service never claimed, so it leaves the other object alone.
        QCOMPARE(connection.objectRegisteredAt(ids.objectPath), &squatter);
        connection.unregisterObject(ids.objectPath);
        QDBusConnection::disconnectFromBus(QStringLiteral("failed-export"));
    }

    void aServiceReleasesItsNameAfterQtDropsTheConnectionName()
    {
        const SingleInstanceIds ids = SingleInstanceIds::forAppId(AppId);
        QObject exported;
        // The test holds a copy too, so the connection stays open after the
        // service goes. Only the service can then release the name.
        QDBusConnection held = otherConnection(QStringLiteral("dropped-connection"));
        {
            SingleInstanceService service(ids, &exported, held);
            QVERIFY(service.claim());
            // Qt forgets the connection's name, but the service still holds
            // the connection, so the instance stays on the bus.
            QDBusConnection::disconnectFromBus(QStringLiteral("dropped-connection"));
            QVERIFY(SingleInstanceService::isRunning(ids));
        }
        QVERIFY(held.isConnected());
        QVERIFY(!SingleInstanceService::isRunning(ids));
    }

    void aClaimWithoutAnObjectFails()
    {
        const SingleInstanceIds ids = SingleInstanceIds::forAppId(AppId);
        auto exported = std::make_unique<QObject>();
        SingleInstanceService service(ids, exported.get());
        exported.reset();
        QVERIFY(!service.claim());
        QVERIFY(!SingleInstanceService::isRunning(ids));
    }

    // The isolation bus has no service directories, so these tests cannot
    // show that forward() never starts a program through D-Bus activation.
    // forward() asks NameHasOwner first and turns auto-start off for that.
    void aSecondLaunchForwardsToTheRunningInstance()
    {
        const SingleInstanceIds ids = SingleInstanceIds::forAppId(AppId);
        QVERIFY(!SingleInstanceService::forward(ids, QStringLiteral("activate"), {QStringLiteral("early")}));

        // The running instance answers from a thread of its own, as another
        // process would, while this thread waits for the reply. The object
        // goes in its own thread when the thread ends.
        QThread thread;
        auto* exported = new QObject;
        auto* adaptor = new InstanceAdaptor(exported);
        exported->moveToThread(&thread);
        connect(&thread, &QThread::finished, exported, &QObject::deleteLater);
        thread.start();
        const auto stop = qScopeGuard([&thread] {
            thread.quit();
            thread.wait();
        });
        QDBusConnection instanceConnection = otherConnection(QStringLiteral("running-instance"));
        {
            SingleInstanceService running(ids, exported, instanceConnection);
            QVERIFY(running.claim());

            QVERIFY(SingleInstanceService::forward(ids, QStringLiteral("activate"), {QStringLiteral("page")}));
            QCOMPARE(adaptor->lastRequest(), QStringLiteral("page"));
            QVERIFY(!SingleInstanceService::forward(ids, QStringLiteral("noSuchMethod"), {}));
        }
        QDBusConnection::disconnectFromBus(QStringLiteral("running-instance"));
        QVERIFY(!SingleInstanceService::forward(ids, QStringLiteral("activate"), {QStringLiteral("late")}));
        QCOMPARE(adaptor->lastRequest(), QStringLiteral("page"));
    }
};

QTEST_GUILESS_MAIN(TestSingleInstanceService)
#include "test_phosphordbus_singleinstance.moc"
