// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// KGlobalAccelBackend::takenKey() against a stand-in org.kde.kglobalaccel on the session bus. ctest runs it on a
// private bus, where the name is free. Where a real kglobalacceld owns the name, the test skips.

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
#include <QTest>

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

namespace PhosphorShortcuts::tests {

/// One key sequence as kglobalacceld sends it: a structure with four numbers.
struct WireKeys
{
    QList<int> keys;
};

inline QDBusArgument& operator<<(QDBusArgument& argument, const WireKeys& wire)
{
    argument.beginStructure();
    argument << wire.keys;
    argument.endStructure();
    return argument;
}

inline const QDBusArgument& operator>>(const QDBusArgument& argument, WireKeys& wire)
{
    argument.beginStructure();
    argument >> wire.keys;
    argument.endStructure();
    return argument;
}

} // namespace PhosphorShortcuts::tests

Q_DECLARE_METATYPE(PhosphorShortcuts::tests::WireKeys)

namespace PhosphorShortcuts::tests {

const QString Service = QStringLiteral("org.kde.kglobalaccel");
const QString Own = QStringLiteral("takenkey_test");
const QString Id = QStringLiteral("toggle");

/// The part of kglobalacceld that takenKey() and the KGlobalAccel client need. The actions stay in the order of their
/// registration, which decides who gets a key. The keys can change later and do not change that order.
class StandIn : public QDBusVirtualObject
{
    Q_OBJECT
public:
    struct Action
    {
        QString component;
        QString id;
        QList<int> keys; ///< the first number of each sequence
    };
    QList<Action> actions;
    QStringList activeComponents;
    bool failList = false;
    bool wrongType = false;
    bool failActive = false;

    QString introspect(const QString&) const override
    {
        return {};
    }

    bool handleMessage(const QDBusMessage& message, const QDBusConnection&) override
    {
        // The call comes from this process, so QtDBus takes the answer from createReply() and nothing is sent.
        const QString member = message.member();
        const QVariantList arguments = message.arguments();
        if (member == QLatin1String("setShortcutKeys")) {
            constexpr uint isDefault = 8;
            const QStringList id = arguments.at(0).toStringList();
            QList<int> keys;
            for (const WireKeys& wire : qdbus_cast<QList<WireKeys>>(arguments.at(1)))
                keys.append(wire.keys.value(0));
            if (!(arguments.at(2).toUInt() & isDefault)) {
                const auto it = std::ranges::find_if(actions, [&id](const Action& a) {
                    return a.component == id.at(0) && a.id == id.at(1);
                });
                if (it == actions.end())
                    actions.append({id.at(0), id.at(1), keys});
                else
                    keys = it->keys; // the stored keys win, as with autoloading
            }
            QList<WireKeys> reply;
            for (const int key : std::as_const(keys))
                reply.append({{key, 0, 0, 0}});
            message.createReply(QVariant::fromValue(reply));
        } else if (member == QLatin1String("actionList")) {
            if (failList) {
                message.createErrorReply(QDBusError::UnknownMethod, QStringLiteral("no such call"));
            } else if (wrongType) {
                message.createReply(42);
            } else {
                const int key = qdbus_cast<WireKeys>(arguments.at(0)).keys.value(0);
                const auto it = std::ranges::find_if(actions, [key](const Action& a) {
                    return a.keys.contains(key);
                });
                message.createReply(it == actions.end() ? QStringList()
                                                        : QStringList{it->component, it->id, it->component, it->id});
            }
        } else if (member == QLatin1String("getComponent")) {
            message.createReply(
                QVariant::fromValue(QDBusObjectPath(QStringLiteral("/component/") + arguments.at(0).toString())));
        } else if (member == QLatin1String("isActive")) {
            if (failActive)
                message.createErrorReply(QDBusError::Failed, QStringLiteral("refused by the test"));
            else
                message.createReply(activeComponents.contains(message.path().section(QLatin1Char('/'), -1)));
        } else {
            message.createReply();
        }
        return true;
    }
};

class TestKGlobalAccelTakenKey : public QObject
{
    Q_OBJECT

    StandIn m_service;
    std::unique_ptr<IBackend> m_backend;

    static int key(const char* text)
    {
        return QKeySequence(QString::fromLatin1(text))[0].toCombined();
    }
    void want(const char* text)
    {
        const QKeySequence keys(QString::fromLatin1(text));
        m_backend->registerShortcut(Id, keys, keys, QStringLiteral("Toggle"), true);
    }

private Q_SLOTS:
    void initTestCase()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected())
            QSKIP("no session bus");
        if (bus.interface()->isServiceRegistered(Service))
            QSKIP("a real kglobalacceld has the name on this bus");
        qDBusRegisterMetaType<WireKeys>();
        qDBusRegisterMetaType<QList<WireKeys>>();
        QVERIFY(bus.registerVirtualObject(QStringLiteral("/"), &m_service, QDBusConnection::SubPath));
        QVERIFY(bus.registerService(Service));
    }

    void init()
    {
        m_service.actions.clear();
        m_service.activeComponents = {Own, QStringLiteral("kwin")};
        m_service.failList = m_service.wrongType = m_service.failActive = false;
        m_backend = createBackend(BackendHint::KGlobalAccel);
    }

    void cleanup()
    {
        m_backend.reset();
    }

    void anActiveProgramThatRegisteredFirstHasTheKey()
    {
        m_service.actions = {{QStringLiteral("kwin"), QStringLiteral("walk"), {key("Alt+`"), key("Meta+`")}}};
        want("Meta+`");
        QCOMPARE(m_backend->takenKey(Id), QKeySequence(QStringLiteral("Meta+`")));
    }

    void theOwnActionThatRegisteredFirstKeepsTheKey()
    {
        want("Meta+`");
        m_service.actions.append({QStringLiteral("kwin"), QStringLiteral("walk"), {key("Meta+`")}});
        QCOMPARE(m_backend->takenKey(Id), std::nullopt);
    }

    void aProgramThatIsNotActiveTakesNothing()
    {
        m_service.activeComponents = {Own};
        m_service.actions = {{QStringLiteral("kwin"), QStringLiteral("walk"), {key("Meta+`")}}};
        want("Meta+`");
        QCOMPARE(m_backend->takenKey(Id), std::nullopt);
    }

    void aFreeKeyIsNotTaken()
    {
        m_service.actions = {{QStringLiteral("kwin"), QStringLiteral("walk"), {key("Alt+`")}}};
        want("Meta+`");
        QCOMPARE(m_backend->takenKey(Id), std::nullopt);
    }

    /// The user set another key in the settings of the desktop. That one counts, not the one that the program asks for.
    void theStoredKeyCounts()
    {
        m_service.actions = {{QStringLiteral("kwin"), QStringLiteral("walk"), {key("Meta+`")}},
                             {Own, Id, {key("Meta+U")}}};
        want("Meta+`");
        QCOMPARE(m_backend->takenKey(Id), std::nullopt);
        m_service.actions.prepend({QStringLiteral("kwin"), QStringLiteral("other"), {key("Meta+U")}});
        QCOMPARE(m_backend->takenKey(Id), QKeySequence(QStringLiteral("Meta+U")));
    }

    void oneKeyThatWorksIsEnough()
    {
        m_service.actions = {{QStringLiteral("kwin"), QStringLiteral("walk"), {key("Meta+`")}},
                             {Own, Id, {key("Meta+`"), key("Meta+U")}}};
        want("Meta+`");
        QCOMPARE(m_backend->takenKey(Id), std::nullopt);
    }

    void aKeyThatTheUserRemovedIsNotTaken()
    {
        m_service.actions = {{QStringLiteral("kwin"), QStringLiteral("walk"), {key("Meta+`")}}, {Own, Id, {}}};
        want("Meta+`");
        QCOMPARE(m_backend->takenKey(Id), std::nullopt);
    }

    /// An answer that is missing or has another form is no proof.
    void noAnswerIsNotTaken()
    {
        m_service.actions = {{QStringLiteral("kwin"), QStringLiteral("walk"), {key("Meta+`")}}};
        QCOMPARE(m_backend->takenKey(Id), std::nullopt); // not registered
        want("Meta+`");
        QVERIFY(m_backend->takenKey(Id));
        m_service.failList = true;
        QCOMPARE(m_backend->takenKey(Id), std::nullopt);
        m_service.failList = false;
        m_service.wrongType = true;
        QCOMPARE(m_backend->takenKey(Id), std::nullopt);
        m_service.wrongType = false;
        m_service.failActive = true;
        QCOMPARE(m_backend->takenKey(Id), std::nullopt);
    }
};

} // namespace PhosphorShortcuts::tests

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(PhosphorShortcuts::tests::Own);
    PhosphorShortcuts::tests::TestKGlobalAccelTakenKey test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_kglobalaccel_takenkey.moc"
