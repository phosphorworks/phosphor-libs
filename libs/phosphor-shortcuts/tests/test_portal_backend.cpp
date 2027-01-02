// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// PortalBackend against a stand-in GlobalShortcuts portal. The stand-in answers
// a BindShortcuts request only when the test says so, as a portal does that
// shows a dialog.
//
// Runs on the private test session bus. It skips where a real portal owns the
// name.

#include <PhosphorShortcuts/Factory.h>
#include <PhosphorShortcuts/IBackend.h>

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusVirtualObject>
#include <QGuiApplication>
#include <QKeySequence>
#include <QMap>
#include <QSignalSpy>
#include <QString>
#include <QTest>
#include <QTimer>
#include <QVariantMap>

#include <memory>
#include <utility>

namespace PhosphorShortcuts::tests {

struct Shortcut
{
    QString id;
    QVariantMap options;
};

QDBusArgument& operator<<(QDBusArgument& argument, const Shortcut& shortcut)
{
    argument.beginStructure();
    argument << shortcut.id << shortcut.options;
    argument.endStructure();
    return argument;
}

const QDBusArgument& operator>>(const QDBusArgument& argument, Shortcut& shortcut)
{
    argument.beginStructure();
    argument >> shortcut.id >> shortcut.options;
    argument.endStructure();
    return argument;
}

const QString kService = QStringLiteral("org.freedesktop.portal.Desktop");
const QString kPath = QStringLiteral("/org/freedesktop/portal/desktop");

/// The stand-in portal, on a connection of its own.
class Portal : public QDBusVirtualObject
{
public:
    struct Request
    {
        QString path;
        QMap<QString, QString> triggers; ///< preferred_trigger of each id
    };

    /// Takes the name from another stand-in that has it.
    explicit Portal(const QString& connection = QStringLiteral("stand-in-portal"))
        : m_name(connection)
        , m_bus(QDBusConnection::connectToBus(QDBusConnection::SessionBus, connection))
    {
        m_bus.registerVirtualObject(kPath, this, QDBusConnection::SubPath);
        owns = m_bus.interface()->registerService(kService, QDBusConnectionInterface::ReplaceExistingService,
                                                  QDBusConnectionInterface::AllowReplacement)
            == QDBusConnectionInterface::ServiceRegistered;
    }
    ~Portal() override
    {
        m_bus.unregisterObject(kPath, QDBusConnection::UnregisterTree);
        m_bus.unregisterService(kService);
        QDBusConnection::disconnectFromBus(m_name);
    }

    /// The user presses a shortcut of @p session, by default the last one. The real portal emits on its own path too.
    void activate(const QString& id, const QString& session = {})
    {
        QDBusMessage signal = QDBusMessage::createSignal(
            kPath, QStringLiteral("org.freedesktop.portal.GlobalShortcuts"), QStringLiteral("Activated"));
        signal.setArguments({QVariant::fromValue(QDBusObjectPath(session.isEmpty() ? sessions.last() : session)), id,
                             qulonglong(1), QVariantMap{}});
        m_bus.send(signal);
    }

    void leave()
    {
        m_bus.unregisterService(kService);
    }

    /// Answers the last request: 0 accepts it, 1 is a refusal of the user.
    void answer(uint code = 0)
    {
        QList<Shortcut> bound;
        for (const auto& [id, trigger] : requests.last().triggers.asKeyValueRange())
            bound.append({id,
                          noDescription
                              ? QVariantMap{}
                              : QVariantMap{{QStringLiteral("trigger_description"), noKeys ? QString() : trigger}}});
        QVariantMap results;
        if (code == 0)
            results.insert(QStringLiteral("shortcuts"),
                           otherType ? QVariant::fromValue(QList<int>{1, 2}) : QVariant::fromValue(bound));
        respond(requests.last().path, code, results);
    }

    QString introspect(const QString&) const override
    {
        return {};
    }

    bool handleMessage(const QDBusMessage& message, const QDBusConnection& bus) override
    {
        const QList<QVariant> arguments = message.arguments();
        if (message.member() == QLatin1String("Register")) {
            if (noRegistry)
                return false;
            if (std::exchange(endsDuringRegister, false)) {
                bus.send(message.createErrorReply(QDBusError::NoReply, QStringLiteral("the portal ended")));
                return true;
            }
            // Late: the real portal runs its calls in threads, so a call that does not wait can overtake this one.
            QTimer::singleShot(20, this, [this, message, id = arguments.at(0).toString()] {
                m_bus.send(appId.isEmpty() ? message.createReply()
                                           : message.createErrorReply(QDBusError::Failed, QStringLiteral("has an id")));
                if (appId.isEmpty())
                    appId = id;
            });
            return true;
        }
        if (message.member() == QLatin1String("CreateSession")) {
            if (appId.isEmpty() && !noRegistry) {
                bus.send(message.createErrorReply(QDBusError::AccessDenied, QStringLiteral("An app id is required")));
                return true;
            }
            const QString path = requestPath(message, qdbus_cast<QVariantMap>(arguments.at(0)));
            bus.send(message.createReply(QVariant::fromValue(QDBusObjectPath(path))));
            sessions.append(
                kPath + QStringLiteral("/session/")
                + qdbus_cast<QVariantMap>(arguments.at(0)).value(QStringLiteral("session_handle_token")).toString());
            respond(path, 0, {{QStringLiteral("session_handle"), sessions.last()}});
            return true;
        }
        if (message.member() == QLatin1String("BindShortcuts")) {
            if (message.signature() != QLatin1String("oa(sa{sv})sa{sv}"))
                return false;
            if (refuseCalls) {
                bus.send(message.createErrorReply(QDBusError::Failed, QStringLiteral("no")));
                ++refusedCalls;
                return true;
            }
            Request request;
            request.path = ownPaths ? kPath + QStringLiteral("/request/own%1").arg(requests.size())
                                    : requestPath(message, qdbus_cast<QVariantMap>(arguments.at(3)));
            for (const Shortcut& shortcut : qdbus_cast<QList<Shortcut>>(arguments.at(1)))
                request.triggers.insert(shortcut.id,
                                        shortcut.options.value(QStringLiteral("preferred_trigger")).toString());
            bus.send(message.createReply(QVariant::fromValue(QDBusObjectPath(request.path))));
            requests.append(request);
            return true;
        }
        return message.member() == QLatin1String("Close");
    }

    QString appId; ///< the program that the portal knows
    QStringList sessions;
    QList<Request> requests;
    bool owns = false;
    bool ownPaths = false; ///< the paths of the requests are not the ones that the specification names
    bool noRegistry = false; ///< an older portal, which has no registry and wants no id
    bool endsDuringRegister = false; ///< the first registration gets no answer, as when the process ends
    bool refuseCalls = false;
    bool noKeys = false; ///< the user took the key of each shortcut away
    bool noDescription = false; ///< the answer does not name the keys
    bool otherType = false; ///< the list of the answer is none of shortcuts
    int refusedCalls = 0;

private:
    static QString requestPath(const QDBusMessage& message, const QVariantMap& options)
    {
        QString sender = message.service().mid(1);
        sender.replace(QLatin1Char('.'), QLatin1Char('_'));
        return kPath
            + QStringLiteral("/request/%1/%2").arg(sender, options.value(QStringLiteral("handle_token")).toString());
    }

    void respond(const QString& path, uint code, const QVariantMap& results)
    {
        QDBusMessage signal = QDBusMessage::createSignal(path, QStringLiteral("org.freedesktop.portal.Request"),
                                                         QStringLiteral("Response"));
        signal.setArguments({code, results});
        m_bus.send(signal);
    }

    QString m_name;
    QDBusConnection m_bus;
};

class TestPortalBackend : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<Portal> m_portal;
    std::unique_ptr<IBackend> m_backend;
    std::unique_ptr<QSignalSpy> m_ready;

    void want(const QString& id, const QString& keys)
    {
        const QKeySequence sequence(keys, QKeySequence::PortableText);
        m_backend->registerShortcut(id, sequence, sequence, QStringLiteral("A shortcut"), true);
        m_backend->flush();
    }
    /// The requests that came after everything on the bus arrived.
    qsizetype settledRequests()
    {
        QTest::qWait(150);
        return m_portal->requests.size();
    }

private Q_SLOTS:
    void initTestCase()
    {
        QCoreApplication::setApplicationName(QStringLiteral("phosphorshortcuts_portal_test"));
        QGuiApplication::setDesktopFileName(QStringLiteral("org.phosphor_works.PortalTest"));
        qDBusRegisterMetaType<Shortcut>();
        qDBusRegisterMetaType<QList<Shortcut>>();
        if (!QDBusConnection::sessionBus().isConnected())
            QSKIP("no session bus");
        if (QDBusConnection::sessionBus().interface()->isServiceRegistered(kService))
            QSKIP("a real portal owns the name");
    }
    void init()
    {
        m_portal = std::make_unique<Portal>();
        QVERIFY(m_portal->owns);
        m_backend = createBackend(BackendHint::Portal);
        m_ready = std::make_unique<QSignalSpy>(m_backend.get(), &IBackend::ready);
    }
    void cleanup()
    {
        m_ready.reset();
        m_backend.reset();
        m_portal.reset();
    }

    void changesDuringARequestGoOutInOneRequest()
    {
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        want(QStringLiteral("a"), QStringLiteral("Meta+B"));
        want(QStringLiteral("a"), QStringLiteral("Meta+C"));
        QCOMPARE(settledRequests(), 1);
        QCOMPARE(m_ready->count(), 0);
        m_portal->answer();
        QTRY_COMPARE(m_portal->requests.size(), 2);
        QCOMPARE(m_portal->requests.last().triggers.value(QStringLiteral("a")), QStringLiteral("LOGO+c"));
        m_portal->answer();
        QTRY_COMPARE(m_ready->count(), 1);
        QCOMPARE(settledRequests(), 2);
        QCOMPARE(m_backend->currentTriggers(QStringLiteral("a")), QStringList{QStringLiteral("LOGO+c")});
    }

    void aChangeBackDuringARequestNeedsNoOther()
    {
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        want(QStringLiteral("a"), QStringLiteral("Meta+B"));
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        m_portal->answer();
        QTRY_COMPARE(m_ready->count(), 1);
        QCOMPARE(settledRequests(), 1);
    }

    void aShortcutThatGoesAndComesBackDuringARequestNeedsNoOther()
    {
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        m_backend->unregisterShortcut(QStringLiteral("a"));
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        m_portal->answer();
        QTRY_COMPARE(m_ready->count(), 1);
        QCOMPARE(settledRequests(), 1);
        QCOMPARE(m_backend->currentTriggers(QStringLiteral("a")), QStringList{QStringLiteral("LOGO+a")});
    }

    void aRefusalIsAskedAgainOnlyForANewKey()
    {
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        want(QStringLiteral("a"), QStringLiteral("Meta+B"));
        QCOMPARE(settledRequests(), 1);
        m_portal->answer(1);
        QTRY_COMPARE(m_portal->requests.size(), 2);
        QCOMPARE(m_portal->requests.last().triggers.value(QStringLiteral("a")), QStringLiteral("LOGO+b"));
        m_portal->answer(1);
        QTRY_COMPARE(m_ready->count(), 1);
        QCOMPARE(settledRequests(), 2);
    }

    void eachRequestCarriesEveryShortcut()
    {
        // xdg-desktop-portal-kde forgets the ones that a request leaves out.
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        m_portal->answer();
        QTRY_COMPARE(m_ready->count(), 1);
        want(QStringLiteral("b"), QStringLiteral("Meta+B"));
        QTRY_COMPARE(m_portal->requests.size(), 2);
        QCOMPARE(m_portal->requests.last().triggers.keys(), (QStringList{QStringLiteral("a"), QStringLiteral("b")}));
        m_portal->answer();
        QTRY_COMPARE(m_ready->count(), 2);

        m_backend->unregisterShortcut(QStringLiteral("a"));
        want(QStringLiteral("b"), QStringLiteral("Meta+C"));
        QTRY_COMPARE(m_portal->requests.size(), 3);
        QCOMPARE(m_portal->requests.last().triggers.keys(), QStringList{QStringLiteral("b")});
    }

    void thePortalGetsTheFormOfTheSpecification_data()
    {
        QTest::addColumn<QString>("keys");
        QTest::addColumn<QString>("trigger");
        QTest::newRow("Meta+A") << QStringLiteral("Meta+A") << QStringLiteral("LOGO+a");
        QTest::newRow("Ctrl+Alt+Shift+Z") << QStringLiteral("Ctrl+Alt+Shift+Z") << QStringLiteral("CTRL+ALT+SHIFT+z");
        QTest::newRow("Meta+`") << QStringLiteral("Meta+`") << QStringLiteral("LOGO+grave");
        QTest::newRow("Ctrl++") << QStringLiteral("Ctrl++") << QStringLiteral("CTRL+plus");
        QTest::newRow("Meta+Space") << QStringLiteral("Meta+Space") << QStringLiteral("LOGO+space");
        QTest::newRow("F12") << QStringLiteral("F12") << QStringLiteral("F12");
        QTest::newRow("Meta+5") << QStringLiteral("Meta+5") << QStringLiteral("LOGO+5");
        QTest::newRow("Shift+Backtab") << QStringLiteral("Shift+Backtab") << QStringLiteral("SHIFT+Tab");
        QTest::newRow("Meta+PgUp") << QStringLiteral("Meta+PgUp") << QStringLiteral("LOGO+Prior");
        QTest::newRow("Meta+Left") << QStringLiteral("Meta+Left") << QStringLiteral("LOGO+Left");
        QTest::newRow("Volume Up") << QStringLiteral("Volume Up") << QStringLiteral("XF86AudioRaiseVolume");
        QTest::newRow("Media Pause") << QStringLiteral("Media Pause") << QStringLiteral("XF86AudioPause");
        QTest::newRow("Meta+SysReq") << QStringLiteral("Meta+SysReq") << QStringLiteral("LOGO+Sys_Req");
        QTest::newRow("Ctrl+K, Ctrl+B") << QStringLiteral("Ctrl+K, Ctrl+B") << QStringLiteral("");
        QTest::newRow("Meta+Num+5") << QStringLiteral("Meta+Num+5") << QStringLiteral("");
        QTest::newRow("Meta+Backtab") << QStringLiteral("Meta+Backtab") << QStringLiteral("LOGO+SHIFT+Tab");
        QTest::newRow("another script") << QStringLiteral("Meta+\u00c4") << QStringLiteral("LOGO+U00E4");
    }
    void thePortalGetsTheFormOfTheSpecification()
    {
        QFETCH(const QString, keys);
        QFETCH(const QString, trigger);
        want(QStringLiteral("a"), keys);
        QTRY_COMPARE(m_portal->requests.size(), 1);
        QCOMPARE(m_portal->requests.last().triggers.value(QStringLiteral("a")), trigger);
    }

    void aPortalWithItsOwnPathsAnswersToo()
    {
        m_portal->ownPaths = true;
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        // The reply with the path arrives before an answer of the user.
        QCOMPARE(settledRequests(), 1);
        m_portal->answer();
        QTRY_COMPARE(m_ready->count(), 1);
    }

    void aFailedCallGoesOutAgainWithTheNextFlush()
    {
        m_portal->refuseCalls = true;
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_ready->count(), 1);
        QCOMPARE(settledRequests(), 0);
        QCOMPARE(m_portal->refusedCalls, 1);
        m_portal->refuseCalls = false;
        m_backend->flush();
        QTRY_COMPARE(m_portal->requests.size(), 1);
        QCOMPARE(m_portal->requests.last().triggers.value(QStringLiteral("a")), QStringLiteral("LOGO+a"));
    }

    void aPortalThatLeavesEndsItsRequest()
    {
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        m_portal->leave();
        QTRY_COMPARE(m_ready->count(), 1);
    }

    void aPortalThatComesBackGetsTheShortcuts()
    {
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        m_portal->answer();
        QTRY_COMPARE(m_ready->count(), 1);
        QSignalSpy changed(m_backend.get(), &IBackend::triggersChanged);
        m_portal.reset();
        QTRY_COMPARE(changed.count(), 1);
        QVERIFY(!m_backend->currentTriggers(QStringLiteral("a")));
        m_portal = std::make_unique<Portal>();
        QTRY_COMPARE(m_portal->requests.size(), 1);
        QCOMPARE(m_portal->requests.last().triggers.value(QStringLiteral("a")), QStringLiteral("LOGO+a"));
    }

    void aShortcutWithoutAKeySaysSo()
    {
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        m_portal->noKeys = true;
        m_portal->answer();
        QTRY_COMPARE(m_ready->count(), 1);
        QCOMPARE(m_backend->currentTriggers(QStringLiteral("a")), QStringList{});
    }

    void anAnswerWithoutAKeyTakesTheOldOneAway_data()
    {
        QTest::addColumn<bool>("otherType");
        QTest::newRow("no description") << false;
        QTest::newRow("another type") << true;
    }
    void anAnswerWithoutAKeyTakesTheOldOneAway()
    {
        QFETCH(const bool, otherType);
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        m_portal->answer();
        QTRY_COMPARE(m_ready->count(), 1);
        QVERIFY(m_backend->currentTriggers(QStringLiteral("a")));
        want(QStringLiteral("a"), QStringLiteral("Meta+B"));
        QTRY_COMPARE(m_portal->requests.size(), 2);
        m_portal->otherType = otherType;
        m_portal->noDescription = !otherType;
        m_portal->answer();
        QTRY_COMPARE(m_ready->count(), 2);
        QVERIFY(!m_backend->currentTriggers(QStringLiteral("a")));
    }

    void aPortalWithAnIdOrWithoutARegistryGetsTheShortcuts_data()
    {
        QTest::addColumn<bool>("noRegistry");
        QTest::newRow("knows the program") << false;
        QTest::newRow("has no registry") << true;
    }
    void aPortalWithAnIdOrWithoutARegistryGetsTheShortcuts()
    {
        QFETCH(const bool, noRegistry);
        // No call is answered yet: this process answers the ones of the backend in the event loop.
        m_portal->noRegistry = noRegistry;
        m_portal->appId = noRegistry ? QString() : QStringLiteral("from.the.Desktop");
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        m_portal->answer();
        QTRY_COMPARE(m_ready->count(), 1);
    }

    void aPortalThatEndsDuringTheRegistrationGetsAnother()
    {
        m_portal->endsDuringRegister = true;
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        QCOMPARE(m_portal->sessions.size(), 1);
    }

    void aPressReachesTheProgram()
    {
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        m_portal->answer();
        QTRY_COMPARE(m_ready->count(), 1);
        QSignalSpy activated(m_backend.get(), &IBackend::activated);
        m_portal->activate(QStringLiteral("a"));
        QTRY_COMPARE(activated.count(), 1);
        QCOMPARE(activated.last().first().toString(), QStringLiteral("a"));
    }

    void aPortalThatTakesOverBeforeTheSessionGetsTheShortcuts()
    {
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        auto next = std::make_unique<Portal>(QStringLiteral("next-portal"));
        QVERIFY(next->owns);
        QTRY_COMPARE(next->requests.size(), 1);
        next->answer();
        QTRY_COMPARE(m_backend->currentTriggers(QStringLiteral("a")), QStringList{QStringLiteral("LOGO+a")});
        QCOMPARE(m_portal->requests.size(), 0);
        m_portal = std::move(next);
    }

    void anotherPortalGetsTheShortcuts_data()
    {
        QTest::addColumn<bool>("answered");
        QTest::newRow("during a request") << false;
        QTest::newRow("with the shortcut bound") << true;
    }
    void anotherPortalGetsTheShortcuts()
    {
        QFETCH(const bool, answered);
        want(QStringLiteral("a"), QStringLiteral("Meta+A"));
        QTRY_COMPARE(m_portal->requests.size(), 1);
        if (answered) {
            m_portal->answer();
        }
        QCOMPARE(settledRequests(), 1);
        // The name changes its owner in one step, as with xdg-desktop-portal --replace.
        auto next = std::make_unique<Portal>(QStringLiteral("next-portal"));
        QVERIFY(next->owns);
        QTRY_COMPARE(next->requests.size(), 1);
        QCOMPARE(m_ready->count(), 1);
        QCOMPARE(next->requests.last().triggers.value(QStringLiteral("a")), QStringLiteral("LOGO+a"));
        next->answer();
        QTRY_COMPARE(m_ready->count(), 2);
        // xdg-desktop-portal-kde still has the old session, and refuses another one with the same path.
        QVERIFY(next->sessions.last() != m_portal->sessions.last());
        QSignalSpy activated(m_backend.get(), &IBackend::activated);
        next->activate(QStringLiteral("a"), m_portal->sessions.last());
        next->activate(QStringLiteral("a"));
        QTest::qWait(150);
        QCOMPARE(activated.count(), 1);
        m_portal = std::move(next);
    }
};

} // namespace PhosphorShortcuts::tests

QTEST_MAIN(PhosphorShortcuts::tests::TestPortalBackend)
#include "test_portal_backend.moc"
