// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// Unit tests for PhosphorShortcuts::createBackend().
//
// Runs on the private test session bus provided by PhosphorTestIsolation,
// where neither org.kde.kglobalaccel nor org.freedesktop.portal.Desktop is
// registered. If run manually on a live desktop bus where one of those names
// is already owned, the bus-dependent cases skip instead of conflicting.

#include <PhosphorShortcuts/Factory.h>
#include <PhosphorShortcuts/IBackend.h>

#include <QByteArrayView>
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QMetaObject>
#include <QObject>
#include <QString>
#include <QTest>

#include <utility>

namespace PhosphorShortcuts::tests {

namespace {

const QString kKGlobalAccelService = QStringLiteral("org.kde.kglobalaccel");
const QString kPortalService = QStringLiteral("org.freedesktop.portal.Desktop");

struct ScopedServiceRegistration
{
    QDBusConnection bus;
    QString service;
    bool registered = false;

    ScopedServiceRegistration(QDBusConnection connection, const QString& serviceName)
        : bus(std::move(connection))
        , service(serviceName)
        , registered(bus.registerService(service))
    {
    }

    ~ScopedServiceRegistration()
    {
        if (registered) {
            bus.unregisterService(service);
        }
    }

    ScopedServiceRegistration(const ScopedServiceRegistration&) = delete;
    ScopedServiceRegistration& operator=(const ScopedServiceRegistration&) = delete;
};

} // namespace

class TestFactory : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QCoreApplication::setApplicationName(QStringLiteral("phosphorshortcuts_factory_test"));
    }

    void autoReturnsNullWhenNoServiceRegistered()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected()) {
            QSKIP("no session bus");
        }
        auto* iface = bus.interface();
        QVERIFY(iface != nullptr);
        if (iface->isServiceRegistered(kKGlobalAccelService) || iface->isServiceRegistered(kPortalService)) {
            QSKIP("a shortcut service is already registered on this bus");
        }

        QCOMPARE(createBackend(BackendHint::Auto).get(), nullptr);
        QCOMPARE(createBackend().get(), nullptr);
    }

    void nativeHintReturnsNull()
    {
        QCOMPARE(createBackend(BackendHint::Native).get(), nullptr);
    }

    void kglobalaccelHintMatchesBuildConfiguration()
    {
        const auto backend = createBackend(BackendHint::KGlobalAccel);
#ifdef PHOSPHORSHORTCUTS_HAVE_KGLOBALACCEL
        QVERIFY(backend != nullptr);
        QCOMPARE(QByteArrayView(backend->metaObject()->className()),
                 QByteArrayView("PhosphorShortcuts::KGlobalAccelBackend"));
#else
        QCOMPARE(backend.get(), nullptr);
#endif
    }

    void portalHintCreatesPortalBackend()
    {
        const auto backend = createBackend(BackendHint::Portal);
        QVERIFY(backend != nullptr);
        QCOMPARE(QByteArrayView(backend->metaObject()->className()),
                 QByteArrayView("PhosphorShortcuts::PortalBackend"));
    }

    void autoSelectsPortalWhenPortalServiceRegistered()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected()) {
            QSKIP("no session bus");
        }
        auto* iface = bus.interface();
        QVERIFY(iface != nullptr);
        if (iface->isServiceRegistered(kKGlobalAccelService) || iface->isServiceRegistered(kPortalService)) {
            QSKIP("a shortcut service is already registered on this bus");
        }

        {
            ScopedServiceRegistration portal(bus, kPortalService);
            QVERIFY(portal.registered);

            const auto backend = createBackend(BackendHint::Auto);
            QVERIFY(backend != nullptr);
            QCOMPARE(QByteArrayView(backend->metaObject()->className()),
                     QByteArrayView("PhosphorShortcuts::PortalBackend"));
        }

        QCOMPARE(createBackend(BackendHint::Auto).get(), nullptr);
    }
};

} // namespace PhosphorShortcuts::tests

QTEST_MAIN(PhosphorShortcuts::tests::TestFactory)
#include "test_factory.moc"
