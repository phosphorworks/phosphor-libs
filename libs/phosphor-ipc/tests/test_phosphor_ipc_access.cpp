// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// The function table and the access check of IpcRouter: which calls run
// while a session is locked, what a reduced call is told, and the second
// check when a deferred reply answers. The session is a bool of the test,
// and the check is the one that an application writes.

#include "ipctesthelpers.h"

#include <PhosphorIpc/IpcAccess.h>
#include <PhosphorIpc/IpcCallContext.h>
#include <PhosphorIpc/IpcEngine.h>
#include <PhosphorIpc/IpcPendingReply.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcRouter.h>
#include <PhosphorIpc/IpcTarget.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QEventLoop>
#include <QJSEngine>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QLocalSocket>
#include <QObject>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QVariantList>

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using namespace PhosphorIpc;
using PhosphorIpcTests::connectClient;
using PhosphorIpcTests::makeCallReq;
using PhosphorIpcTests::readLines;
using PhosphorIpcTests::roundtrip;
using PhosphorIpcTests::RouterFixture;
using PhosphorIpcTests::send;

namespace {

// An object that builds a part of a target's answer.
class Helper : protected IpcCallContext
{
public:
    bool isCallReduced() const
    {
        return isReduced();
    }
};

// A C++ list that a script object can hold.
class ScriptList : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList items MEMBER items)
public:
    QVariantList items;
};

class Windows : public QObject, protected IpcCallContext
{
    Q_OBJECT
public:
    int runs = 0;
    std::vector<IpcPendingReply> replies;

    Q_INVOKABLE void close(const QString& windowId)
    {
        Q_UNUSED(windowId)
        ++runs;
    }
    Q_INVOKABLE QJsonObject list()
    {
        ++runs;
        return describe(isReduced());
    }
    Q_INVOKABLE int count()
    {
        ++runs;
        return isReduced() ? -1 : 2;
    }
    // Two overloads, one function.
    Q_INVOKABLE void unclassed()
    {
        ++runs;
    }
    Q_INVOKABLE void unclassed(int value)
    {
        Q_UNUSED(value)
        ++runs;
    }
    Q_INVOKABLE void listLater()
    {
        replies.push_back(deferReply());
    }
    // Asks in the method, and not when it answers.
    Q_INVOKABLE void listLaterAsksEarly()
    {
        Q_UNUSED(isReduced())
        replies.push_back(deferReply());
        Q_UNUSED(isReduced())
    }
    // Asks nobody, its context or its pending reply.
    Q_INVOKABLE void failLater(const QString& ask)
    {
        replies.push_back(deferReply());
        if (ask == QLatin1String("context")) {
            Q_UNUSED(isReduced())
        } else if (ask == QLatin1String("reply")) {
            Q_UNUSED(replies.back().isReduced())
        }
        sendErrorReply(QStringLiteral("NO_WINDOW"), QStringLiteral("secret"));
    }
    // Defers, runs duringCall, and asks its context.
    Q_INVOKABLE void listLaterAsksInLoop()
    {
        replies.push_back(deferReply());
        duringCall();
        Q_UNUSED(isReduced())
    }
    // Asks, and answers with what `build` gives.
    std::function<QJsonObject()> build;
    Q_INVOKABLE QJsonObject listBuiltElsewhere()
    {
        Q_UNUSED(isReduced())
        return build();
    }
    QVariantList scripts;
    Q_INVOKABLE QVariantList listOfScripts()
    {
        Q_UNUSED(isReduced())
        return scripts;
    }
    // The same, in a type that a direct invoke() does not look into.
    Q_INVOKABLE QList<QVariantList> nestedWithoutAsking(int levels)
    {
        QVariantList inner{QStringLiteral("secret")};
        for (int i = 0; i < levels; ++i) {
            inner = QVariantList{QVariant(inner)};
        }
        return {inner};
    }
    Q_INVOKABLE QJsonValue undefinedValue()
    {
        return QJsonValue(QJsonValue::Undefined);
    }
    // Asks, and lets the router run another function.
    IpcRouter* router = nullptr;
    IpcRouter::InvokeOutcome innerOutcome = IpcRouter::InvokeOutcome::Ok;
    Q_INVOKABLE QVariant listThroughRouter(const QString& function)
    {
        Q_UNUSED(isReduced())
        QString message;
        const QVariant inner = router->invoke(QStringLiteral("windows"), function, {}, &innerOutcome, &message);
        return inner.isValid() ? inner : QVariant(message);
    }
    Q_INVOKABLE int countAsking()
    {
        return isReduced() ? -1 : 2;
    }
    Q_INVOKABLE void failWithoutAsking()
    {
        sendErrorReply(QStringLiteral("secret"));
    }
    // Forgets that it can be reduced.
    Q_INVOKABLE QJsonObject listWithoutAsking()
    {
        return describe(false);
    }
    Q_INVOKABLE void failReduced(bool ask)
    {
        if (ask) {
            Q_UNUSED(isReduced())
        }
        sendErrorReply(QStringLiteral("NO_WINDOW"), QStringLiteral("no window"),
                       {{QStringLiteral("title"), QStringLiteral("secret")}});
    }
    Helper helper;
    bool helperReduced = false;
    Q_INVOKABLE QJsonObject listThroughHelper(bool ask)
    {
        helperReduced = helper.isCallReduced();
        return describe(ask ? isReduced() : helperReduced);
    }
    Q_INVOKABLE void closeLater()
    {
        replies.push_back(deferReply());
    }
    // Stands for a nested event loop in which the session locks.
    std::function<void()> duringCall;
    Q_INVOKABLE QJsonObject listAfterLock(bool ask)
    {
        duringCall();
        return describe(ask && isReduced());
    }
    Q_INVOKABLE void failAfterLock()
    {
        duringCall();
        sendErrorReply(QStringLiteral("NO_WINDOW"), QStringLiteral("no secret"));
    }
    Q_INVOKABLE void lock()
    {
        duringCall();
    }
    bool reducedOutsideCall() const
    {
        return isReduced();
    }
    static QJsonObject describe(bool reduced)
    {
        QJsonObject window{{QStringLiteral("id"), QStringLiteral("w1")}};
        if (!reduced) {
            window.insert(QStringLiteral("title"), QStringLiteral("secret"));
        }
        return window;
    }
};

// A router whose check knows a session that the test locks.
struct Session
{
    RouterFixture fixture;
    Windows windows;
    bool locked = false;
    QList<IpcCallInfo> seen;

    bool start()
    {
        fixture.router.setFunctionInfo(QStringLiteral("windows"),
                                       {
                                           {QStringLiteral("close"), IpcLockClass::Refused},
                                           {QStringLiteral("closeLater"), IpcLockClass::Refused},
                                           {QStringLiteral("list"), IpcLockClass::Reduced},
                                           {QStringLiteral("listLater"), IpcLockClass::Reduced, 10000},
                                           {QStringLiteral("listLaterAsksEarly"), IpcLockClass::Reduced},
                                           {QStringLiteral("listWithoutAsking"), IpcLockClass::Reduced},
                                           {QStringLiteral("failLater"), IpcLockClass::Reduced},
                                           {QStringLiteral("listLaterAsksInLoop"), IpcLockClass::Reduced},
                                           {QStringLiteral("listBuiltElsewhere"), IpcLockClass::Reduced},
                                           {QStringLiteral("undefinedValue"), IpcLockClass::Reduced},
                                           {QStringLiteral("nestedWithoutAsking"), IpcLockClass::Reduced},
                                           {QStringLiteral("listOfScripts"), IpcLockClass::Reduced},
                                           {QStringLiteral("listThroughRouter"), IpcLockClass::Reduced},
                                           {QStringLiteral("failWithoutAsking"), IpcLockClass::Reduced},
                                           {QStringLiteral("countAsking"), IpcLockClass::Allowed},
                                           {QStringLiteral("failReduced"), IpcLockClass::Reduced},
                                           {QStringLiteral("listThroughHelper"), IpcLockClass::Reduced},
                                           {QStringLiteral("count"), IpcLockClass::Allowed},
                                           {QStringLiteral("unclassed"), std::nullopt, 500},
                                           {QStringLiteral("listAfterLock"), IpcLockClass::Reduced},
                                           {QStringLiteral("failAfterLock"), IpcLockClass::Refused},
                                           {QStringLiteral("lock"), IpcLockClass::Refused},
                                       });
        windows.router = &fixture.router;
        fixture.router.setAccessCheck([this](const IpcCallInfo& call) {
            return check(call);
        });
        return fixture.valid() && fixture.router.registerTarget(QStringLiteral("windows"), &windows)
            && fixture.router.start(fixture.sockPath);
    }
    IpcAccess check(const IpcCallInfo& call)
    {
        seen.append(call);
        if (!locked || call.lockClass == IpcLockClass::Allowed) {
            return {};
        }
        if (call.lockClass == IpcLockClass::Reduced) {
            return {IpcAccess::Kind::Reduce, {}, {}};
        }
        return {IpcAccess::Kind::Deny, QString::fromUtf8(ErrorCode::SessionLocked),
                QStringLiteral("the session is locked")};
    }
    QJsonObject call(const QString& target, const QString& function, const QJsonArray& args = {}) const
    {
        QString problem;
        const auto answer = roundtrip(fixture.sockPath, makeCallReq(3, target, function, args), &problem);
        return answer ? *answer : QJsonObject{{QStringLiteral("problem"), problem}};
    }
};

QString codeOf(const QJsonObject& answer)
{
    return answer.value(QLatin1String("code")).toString();
}

const QString locked = QString::fromUtf8(ErrorCode::SessionLocked);

} // namespace

class TestPhosphorIpcAccess : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        qmlRegisterType<IpcTarget>("PhosphorIpcTest", 1, 0, "IpcTarget");
    }

    void withoutACheckEachCallRuns()
    {
        RouterFixture fixture;
        Windows windows;
        QVERIFY(!fixture.router.hasAccessCheck());
        QVERIFY(fixture.router.registerTarget(QStringLiteral("windows"), &windows));
        QVERIFY(fixture.router.start(fixture.sockPath));
        QString problem;
        const auto answer =
            roundtrip(fixture.sockPath, makeCallReq(1, QStringLiteral("windows"), QStringLiteral("list")), &problem);
        QVERIFY2(answer, qPrintable(problem));
        QCOMPARE(answer->value(QLatin1String("result")).toObject(), Windows::describe(false));
        QVERIFY(!windows.reducedOutsideCall());

        // An empty check takes the check away again.
        fixture.router.setAccessCheck([](const IpcCallInfo&) {
            return IpcAccess{IpcAccess::Kind::Deny, {}, {}};
        });
        QVERIFY(fixture.router.hasAccessCheck());
        fixture.router.setAccessCheck({});
        QVERIFY(!fixture.router.hasAccessCheck());
    }

    void lockClassDecides()
    {
        Session session;
        QVERIFY(session.start());
        const QString windows = QStringLiteral("windows");
        const QString close = QStringLiteral("close");
        const QJsonArray id{QStringLiteral("w1")};

        QCOMPARE(session.call(windows, close, id).value(QLatin1String("type")).toString(), QStringLiteral("reply"));
        QCOMPARE(session.call(windows, QStringLiteral("list")).value(QLatin1String("result")).toObject(),
                 Windows::describe(false));
        QCOMPARE(session.windows.runs, 2);

        session.locked = true;
        const QJsonObject refused = session.call(windows, close, id);
        QCOMPARE(codeOf(refused), locked);
        QCOMPARE(refused.value(QLatin1String("message")).toString(), QStringLiteral("the session is locked"));
        QCOMPARE(refused.value(QLatin1String("id")).toInt(), 3);
        // The function did not run.
        QCOMPARE(session.windows.runs, 2);
        QCOMPARE(session.call(windows, QStringLiteral("list")).value(QLatin1String("result")).toObject(),
                 Windows::describe(true));
        QCOMPARE(session.call(windows, QStringLiteral("count")).value(QLatin1String("result")).toInt(), 2);
    }

    void checkRunsBeforeTheArguments()
    {
        Session session;
        QVERIFY(session.start());
        session.locked = true;
        // Neither a wrong count nor a wrong type shows through a refusal.
        QCOMPARE(codeOf(session.call(QStringLiteral("windows"), QStringLiteral("close"))), locked);
        QCOMPARE(codeOf(session.call(QStringLiteral("windows"), QStringLiteral("unclassed"),
                                     {QJsonObject{{QStringLiteral("a"), 1}}})),
                 locked);
        // The check decides about functions that exist.
        session.seen.clear();
        QCOMPARE(codeOf(session.call(QStringLiteral("windows"), QStringLiteral("nothing"))),
                 QString::fromUtf8(ErrorCode::NoSuchFn));
        QVERIFY(session.seen.isEmpty());
    }

    void checkSeesTheCaller()
    {
        Session session;
        QVERIFY(session.start());
        session.call(QStringLiteral("windows"), QStringLiteral("unclassed"));
        QCOMPARE(session.seen.size(), 1);
        const IpcCallInfo wire = session.seen.first();
        QCOMPARE(wire.target, QStringLiteral("windows"));
        QCOMPARE(wire.function, QStringLiteral("unclassed"));
        QVERIFY(!wire.lockClass);
        QVERIFY(wire.connectionId != 0);
        QCOMPARE(wire.connectionPid, QCoreApplication::applicationPid());

        // A direct invoke() has no connection, and the check applies.
        session.seen.clear();
        session.locked = true;
        IpcRouter::InvokeOutcome outcome = IpcRouter::InvokeOutcome::Ok;
        QString message;
        session.fixture.router.invoke(QStringLiteral("windows"), QStringLiteral("unclassed"), {}, &outcome, &message);
        QCOMPARE(outcome, IpcRouter::InvokeOutcome::Denied);
        QCOMPARE(message, QStringLiteral("the session is locked"));
        QCOMPARE(session.seen.size(), 1);
        QCOMPARE(session.seen.first().connectionId, quint64(0));
        QCOMPARE(session.seen.first().connectionPid, qint64(0));
    }

    void denyWithoutACodeIsAccessDenied()
    {
        Session session;
        QVERIFY(session.start());
        session.fixture.router.setAccessCheck([](const IpcCallInfo& call) {
            return call.connectionPid == QCoreApplication::applicationPid() ? IpcAccess{IpcAccess::Kind::Deny, {}, {}}
                                                                            : IpcAccess{};
        });
        const QJsonObject answer = session.call(QStringLiteral("windows"), QStringLiteral("count"));
        QCOMPARE(codeOf(answer), QString::fromUtf8(ErrorCode::AccessDenied));
        QVERIFY(answer.value(QLatin1String("message")).toString().contains(QStringLiteral("windows.count")));
    }

    void functionWithoutAClassIsRefusedWhileLocked()
    {
        Session session;
        QQmlEngine engine;
        IpcEngine::install(&engine, &session.fixture.router);
        const std::unique_ptr<QObject> theme = create(engine, R"(import PhosphorIpcTest 1.0
IpcTarget {
    target: "theme"
    functions: [
        { name: "mode", lockClass: "allowed", timeoutMs: 100 },
        { name: "status", lockClass: "reduced" }
    ]
    function mode() { return "dark" }
    function status() { return isReduced() ? "short" : "long" }
    function setMode(mode) { return mode }
})");
        QVERIFY(theme);
        QVERIFY(session.start());
        QCOMPARE(session.fixture.router.functionsWithoutClass(),
                 QStringList({QStringLiteral("theme.setMode"), QStringLiteral("windows.unclassed")}));

        const QString themeName = QStringLiteral("theme");
        const QJsonArray dark{QStringLiteral("dark")};
        QCOMPARE(session.call(themeName, QStringLiteral("setMode"), dark).value(QLatin1String("result")).toString(),
                 QStringLiteral("dark"));
        QCOMPARE(session.call(themeName, QStringLiteral("status")).value(QLatin1String("result")).toString(),
                 QStringLiteral("long"));
        session.locked = true;
        QCOMPARE(codeOf(session.call(themeName, QStringLiteral("setMode"), dark)), locked);
        QCOMPARE(codeOf(session.call(QStringLiteral("windows"), QStringLiteral("unclassed"))), locked);
        QCOMPARE(session.windows.runs, 0);
        QCOMPARE(session.call(themeName, QStringLiteral("mode")).value(QLatin1String("result")).toString(),
                 QStringLiteral("dark"));
        QCOMPARE(session.call(themeName, QStringLiteral("status")).value(QLatin1String("result")).toString(),
                 QStringLiteral("short"));
    }

    void qmlTableFollowsItsTarget()
    {
        RouterFixture fixture;
        QQmlEngine engine;
        IpcEngine::install(&engine, &fixture.router);
        const QByteArray source = R"(import PhosphorIpcTest 1.0
IpcTarget {
    target: "theme"
    property bool classed: true
    functions: classed ? [{ name: "mode", lockClass: "allowed" }] : []
    function mode() { return "dark" }
})";
        std::unique_ptr<QObject> theme = create(engine, source);
        QVERIFY(theme);
        QVERIFY(fixture.router.functionsWithoutClass().isEmpty());
        // A later change of the property.
        theme->setProperty("classed", false);
        QCOMPARE(fixture.router.functionsWithoutClass(), QStringList(QStringLiteral("theme.mode")));
        theme->setProperty("classed", true);
        QVERIFY(fixture.router.functionsWithoutClass().isEmpty());

        // The table goes with the item: another target of the name does not
        // get its classes.
        theme.reset();
        theme = create(engine, R"(import PhosphorIpcTest 1.0
IpcTarget {
    target: "theme"
    function mode() { return "dark" }
})");
        QVERIFY(theme);
        QCOMPARE(fixture.router.functionsWithoutClass(), QStringList(QStringLiteral("theme.mode")));
    }

    void rejectedQmlTargetKeepsTheTableOfTheOwner()
    {
        Session session;
        QVERIFY(session.start());
        QQmlEngine engine;
        IpcEngine::install(&engine, &session.fixture.router);
        const QStringList before = session.fixture.router.functionsWithoutClass();
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("duplicate target 'windows'")));
        std::unique_ptr<QObject> second = create(engine, R"(import PhosphorIpcTest 1.0
IpcTarget { target: "windows"; functions: [{ name: "close", lockClass: "allowed" }] })");
        QVERIFY(second);
        second.reset();
        QCOMPARE(session.fixture.router.functionsWithoutClass(), before);
        session.locked = true;
        QCOMPARE(codeOf(session.call(QStringLiteral("windows"), QStringLiteral("close"))), locked);
    }

    void badTableEntriesWarn()
    {
        RouterFixture fixture;
        QQmlEngine engine;
        IpcEngine::install(&engine, &fixture.router);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("'open' is not a value of lockClass")));
        const std::unique_ptr<QObject> theme = create(engine, R"(import PhosphorIpcTest 1.0
IpcTarget {
    target: "theme"
    functions: [{ name: "mode", lockClass: "open" }]
    function mode() { return "dark" }
})");
        QVERIFY(theme);
        QCOMPARE(fixture.router.functionsWithoutClass(), QStringList(QStringLiteral("theme.mode")));

        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("an entry without a name")));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("the second entry for 'mode'")));
        fixture.router.setFunctionInfo(QStringLiteral("theme"),
                                       {{QString(), IpcLockClass::Allowed},
                                        {QStringLiteral("mode"), std::nullopt},
                                        {QStringLiteral("mode"), IpcLockClass::Allowed}});
        // The first entry stands.
        QCOMPARE(fixture.router.functionsWithoutClass(), QStringList(QStringLiteral("theme.mode")));
    }

    // A call starts while the session is unlocked, and is answered after the
    // lock.
    void deferredReplyIsCheckedAgain()
    {
        Session session;
        QVERIFY(session.start());
        QLocalSocket client;
        QVERIFY(connectClient(client, session.fixture.sockPath));
        const QString windows = QStringLiteral("windows");
        send(client, makeCallReq(1, windows, QStringLiteral("closeLater")));
        send(client, makeCallReq(2, windows, QStringLiteral("closeLater")));
        send(client, makeCallReq(3, windows, QStringLiteral("listLater")));
        send(client, makeCallReq(4, windows, QStringLiteral("listLater")));
        send(client, makeCallReq(5, windows, QStringLiteral("listLater")));
        send(client, makeCallReq(6, windows, QStringLiteral("listLater")));
        send(client, makeCallReq(7, windows, QStringLiteral("listLater")));
        QTRY_COMPARE(session.windows.replies.size(), std::size_t(7));
        std::vector<IpcPendingReply>& replies = session.windows.replies;
        QVERIFY(!replies[3].isReduced());

        session.locked = true;
        // A refused function: neither its result nor its error goes out.
        QVERIFY(replies[0].isReduced());
        QVERIFY(!replies[0].finish(QStringLiteral("secret")));
        QVERIFY(!replies[1].fail(QStringLiteral("NO_WINDOW"), QStringLiteral("secret")));
        // A reduced one that asks.
        QVERIFY(replies[2].isReduced());
        QVERIFY(replies[2].finish(Windows::describe(replies[2].isReduced())));
        // One that asked before the lock, and errors of reduced calls. The
        // text and the detail of an error can be private too.
        QVERIFY(!replies[3].finish(Windows::describe(false)));
        QVERIFY(!replies[4].fail(QStringLiteral("NO_WINDOW"), QStringLiteral("no secret"),
                                 {{QStringLiteral("title"), QStringLiteral("secret")}}));
        QVERIFY(replies[5].isReduced());
        QVERIFY(replies[5].fail(QStringLiteral("CANCELED"), QStringLiteral("stopped")));
        // A dropped call has only the text of the router.
        replies[6] = IpcPendingReply();

        const QList<QJsonObject> answers = readLines(client, 7);
        QCOMPARE(answers.size(), 7);
        QCOMPARE(codeOf(answers.at(0)), locked);
        QCOMPARE(answers.at(0).value(QLatin1String("id")).toInt(), 1);
        QCOMPARE(codeOf(answers.at(1)), locked);
        QCOMPARE(answers.at(2).value(QLatin1String("result")).toObject(), Windows::describe(true));
        QCOMPARE(codeOf(answers.at(3)), locked);
        QCOMPARE(answers.at(3).value(QLatin1String("id")).toInt(), 4);
        QCOMPARE(codeOf(answers.at(4)), locked);
        QCOMPARE(codeOf(answers.at(5)), QStringLiteral("CANCELED"));
        QCOMPARE(codeOf(answers.at(6)), QString::fromUtf8(ErrorCode::CallAbandoned));
        for (const QJsonObject& answer : answers) {
            QVERIFY(!writeLine(answer).contains("secret"));
        }
    }

    // An action that defers asks isReduced() before it acts, also when
    // nobody waits for its answer.
    void pendingReplyWithoutAClientIsChecked()
    {
        Session session;
        QVERIFY(session.start());
        const QString windows = QStringLiteral("windows");
        std::vector<IpcPendingReply>& replies = session.windows.replies;
        QVERIFY(!IpcPendingReply().isReduced());

        session.fixture.router.invoke(windows, QStringLiteral("listLater"), {});
        QCOMPARE(replies.size(), std::size_t(1));
        QVERIFY(!replies[0].isValid());
        QVERIFY(!replies[0].isReduced());

        QLocalSocket client;
        QVERIFY(connectClient(client, session.fixture.sockPath));
        send(client, makeCallReq(1, windows, QStringLiteral("listLater")));
        QTRY_COMPARE(replies.size(), std::size_t(2));
        QSignalSpy closed(&session.fixture.router, &IpcRouter::connectionClosed);
        client.disconnectFromServer();
        QTRY_COMPARE(closed.count(), 1);
        QVERIFY(!replies[1].isReduced());

        session.locked = true;
        QVERIFY(replies[0].isReduced());
        QVERIFY(replies[1].isReduced());
        // The answer moves with the object.
        const IpcPendingReply moved = std::move(replies[1]);
        QVERIFY(moved.isReduced());
        QVERIFY(!replies[1].isReduced());
    }

    void pendingReplyWithoutARouterIsReduced()
    {
        IpcPendingReply reply;
        {
            Session session;
            QVERIFY(session.start());
            session.fixture.router.invoke(QStringLiteral("windows"), QStringLiteral("listLater"), {});
            QCOMPARE(session.windows.replies.size(), std::size_t(1));
            reply = std::move(session.windows.replies.front());
            QVERIFY(!reply.isReduced());
        }
        QVERIFY(reply.isReduced());
    }

    // The session locks in a nested event loop of a method.
    void lockDuringTheMethod()
    {
        Session session;
        QVERIFY(session.start());
        const QString windows = QStringLiteral("windows");
        session.windows.duringCall = [&session] {
            session.locked = true;
        };
        QCOMPARE(codeOf(session.call(windows, QStringLiteral("listAfterLock"), {false})), locked);
        // The method asks after the loop, and is told.
        session.locked = false;
        QCOMPARE(
            session.call(windows, QStringLiteral("listAfterLock"), {true}).value(QLatin1String("result")).toObject(),
            Windows::describe(true));
        session.locked = false;
        const QJsonObject failed = session.call(windows, QStringLiteral("failAfterLock"));
        QCOMPARE(codeOf(failed), locked);
        QVERIFY(!writeLine(failed).contains("secret"));
        // A call without a result says nothing, so it succeeds.
        session.locked = false;
        QCOMPARE(session.call(windows, QStringLiteral("lock")).value(QLatin1String("type")).toString(),
                 QStringLiteral("reply"));
        QVERIFY(session.locked);

        // The same for an untyped QML function, which gives an undefined
        // value.
        QQmlEngine engine;
        IpcEngine::install(&engine, &session.fixture.router);
        engine.rootContext()->setContextProperty(QStringLiteral("windowsObject"), &session.windows);
        const std::unique_ptr<QObject> lockTarget = create(engine, R"(import PhosphorIpcTest 1.0
IpcTarget {
    target: "session"
    functions: [{ name: "lock", lockClass: "refused" }, { name: "lockAndTell", lockClass: "refused" }]
    function lock() { windowsObject.lock() }
    function lockAndTell() { windowsObject.lock(); return "secret" }
})");
        QVERIFY(lockTarget);
        session.locked = false;
        QCOMPARE(
            session.call(QStringLiteral("session"), QStringLiteral("lock")).value(QLatin1String("type")).toString(),
            QStringLiteral("reply"));
        QVERIFY(session.locked);
        session.locked = false;
        QCOMPARE(codeOf(session.call(QStringLiteral("session"), QStringLiteral("lockAndTell"))), locked);

        // The same for a deferred one.
        session.locked = false;
        QLocalSocket client;
        QVERIFY(connectClient(client, session.fixture.sockPath));
        send(client, makeCallReq(9, windows, QStringLiteral("closeLater")));
        QTRY_COMPARE(session.windows.replies.size(), std::size_t(1));
        session.locked = true;
        QVERIFY(session.windows.replies.front().finish());
        const QList<QJsonObject> answers = readLines(client, 1);
        QCOMPARE(answers.size(), 1);
        QCOMPARE(answers.first().value(QLatin1String("type")).toString(), QStringLiteral("reply"));
    }

    void functionInfoGivesTheTable()
    {
        Session session;
        QVERIFY(session.start());
        const QList<IpcFunctionInfo> table = session.fixture.router.functionInfo(QStringLiteral("windows"));
        QStringList names;
        for (const IpcFunctionInfo& info : table) {
            names.append(info.name);
            if (info.name == QLatin1String("listLater")) {
                QCOMPARE(info.timeoutMs, 10000);
                QVERIFY(info.lockClass == IpcLockClass::Reduced);
            }
        }
        QVERIFY(names.contains(QStringLiteral("listLater")));
        QVERIFY(std::is_sorted(names.cbegin(), names.cend()));

        QQmlEngine engine;
        IpcEngine::install(&engine, &session.fixture.router);
        const std::unique_ptr<QObject> theme = create(engine, R"(import PhosphorIpcTest 1.0
IpcTarget { target: "theme"; functions: [{ name: "scan", lockClass: "refused", timeoutMs: 700 }] })");
        QVERIFY(theme);
        const QList<IpcFunctionInfo> qml = session.fixture.router.functionInfo(QStringLiteral("theme"));
        QCOMPARE(qml.size(), 1);
        QCOMPARE(qml.first().name, QStringLiteral("scan"));
        QCOMPARE(qml.first().timeoutMs, 700);
        QVERIFY(qml.first().lockClass == IpcLockClass::Refused);
        QVERIFY(session.fixture.router.functionInfo(QStringLiteral("nothing")).isEmpty());
    }

    // The router dropped the QML target, and a C++ target took its name.
    void replacedQmlTargetLeavesTheTableAlone()
    {
        RouterFixture fixture;
        QQmlEngine engine;
        IpcEngine::install(&engine, &fixture.router);
        const QString name = QStringLiteral("windows");
        std::unique_ptr<QObject> old = create(engine, R"(import PhosphorIpcTest 1.0
IpcTarget {
    target: "windows"
    property string closeClass: "refused"
    functions: [{ name: "close", lockClass: closeClass }]
})");
        QVERIFY(old);
        fixture.router.unregisterTarget(name);
        Windows windows;
        QVERIFY(fixture.router.registerTarget(name, &windows));
        // The table of the item went with its registration.
        QVERIFY(fixture.router.functionInfo(name).isEmpty());
        fixture.router.setFunctionInfo(name, {{QStringLiteral("close"), IpcLockClass::Refused, 42}});

        old->setProperty("closeClass", QStringLiteral("allowed"));
        QCOMPARE(fixture.router.functionInfo(name).size(), 1);
        QVERIFY(fixture.router.functionInfo(name).first().lockClass == IpcLockClass::Refused);
        old.reset();
        QCOMPARE(fixture.router.functionInfo(name).size(), 1);
        QCOMPARE(fixture.router.functionInfo(name).first().timeoutMs, 42);
    }

    // A table that a C++ target gives with its object goes with it.
    void tableOfAnObjectGoesWithIt()
    {
        RouterFixture fixture;
        const QString name = QStringLiteral("windows");
        const QList<IpcFunctionInfo> table{{QStringLiteral("close"), IpcLockClass::Allowed}};
        auto first = std::make_unique<Windows>();
        fixture.router.setFunctionInfo(name, table, first.get());
        // Not registered yet.
        QVERIFY(fixture.router.functionInfo(name).isEmpty());
        QVERIFY(fixture.router.registerTarget(name, first.get()));
        fixture.router.setFunctionInfo(name, table, first.get());
        QCOMPARE(fixture.router.functionInfo(name).size(), 1);
        first.reset();
        QVERIFY(fixture.router.functionInfo(name).isEmpty());

        // A table without an object stays for the next target.
        Windows second;
        QVERIFY(fixture.router.registerTarget(name, &second));
        fixture.router.setFunctionInfo(name, table);
        fixture.router.unregisterTarget(name);
        QCOMPARE(fixture.router.functionInfo(name).size(), 1);
    }

    void qmlTargetWithoutFunctionsKeepsTheCppTable()
    {
        RouterFixture fixture;
        QQmlEngine engine;
        IpcEngine::install(&engine, &fixture.router);
        const QString name = QStringLiteral("theme");
        fixture.router.setFunctionInfo(name, {{QStringLiteral("mode"), IpcLockClass::Allowed}});
        std::unique_ptr<QObject> theme = create(engine, R"(import PhosphorIpcTest 1.0
IpcTarget {
    target: "theme"
    function mode() { return "dark" }
})");
        QVERIFY(theme);
        QVERIFY(fixture.router.functionsWithoutClass().isEmpty());
        theme.reset();
        QCOMPARE(fixture.router.functionInfo(name).size(), 1);
    }

    // A function of the class Reduced whose target forgets to ask, or asks
    // the wrong object. Nothing that it says goes out.
    void targetThatDoesNotAskIsRefused()
    {
        Session session;
        QVERIFY(session.start());
        const QString windows = QStringLiteral("windows");
        const QString list = QStringLiteral("listWithoutAsking");
        const QString fail = QStringLiteral("failReduced");
        QCOMPARE(session.call(windows, list).value(QLatin1String("result")).toObject(), Windows::describe(false));
        QCOMPARE(codeOf(session.call(windows, fail, {false})), QStringLiteral("NO_WINDOW"));

        session.locked = true;
        const QJsonObject answer = session.call(windows, list);
        QCOMPARE(codeOf(answer), locked);
        QVERIFY(!writeLine(answer).contains("secret"));
        const QJsonObject error = session.call(windows, fail, {false});
        QCOMPARE(codeOf(error), locked);
        QVERIFY(!writeLine(error).contains("secret"));
        // The target asked, so the error is its own decision.
        QCOMPARE(codeOf(session.call(windows, fail, {true})), QStringLiteral("NO_WINDOW"));

        QLocalSocket client;
        QVERIFY(connectClient(client, session.fixture.sockPath));
        send(client, makeCallReq(1, windows, QStringLiteral("listLater")));
        send(client, makeCallReq(2, windows, QStringLiteral("listLater")));
        send(client, makeCallReq(3, windows, QStringLiteral("listLater")));
        send(client, makeCallReq(4, windows, QStringLiteral("listLaterAsksEarly")));
        std::vector<IpcPendingReply>& replies = session.windows.replies;
        QTRY_COMPARE(replies.size(), std::size_t(4));
        // A target that never asks, one that asks the context after the
        // method, and one that asked in the method alone.
        QVERIFY(!replies[0].finish(Windows::describe(false)));
        QVERIFY(!replies[1].finish(Windows::describe(session.windows.reducedOutsideCall())));
        QVERIFY(!replies[2].fail(QStringLiteral("NO_WINDOW"), QStringLiteral("secret")));
        QVERIFY(!replies[3].finish(Windows::describe(false)));
        const QList<QJsonObject> answers = readLines(client, 4);
        QCOMPARE(answers.size(), 4);
        for (const QJsonObject& deferred : answers) {
            QCOMPARE(codeOf(deferred), locked);
            QVERIFY(!writeLine(deferred).contains("secret"));
        }
    }

    // sendErrorReply() after deferReply(). The question to the context and
    // the one to the pending reply both count, because the method itself
    // builds the error.
    void failureAfterADeferral()
    {
        Session session;
        QVERIFY(session.start());
        session.locked = true;
        const QString windows = QStringLiteral("windows");
        const QString fail = QStringLiteral("failLater");
        const QJsonObject answer = session.call(windows, fail, {QStringLiteral("nobody")});
        QCOMPARE(codeOf(answer), locked);
        QVERIFY(!writeLine(answer).contains("secret"));
        QCOMPARE(codeOf(session.call(windows, fail, {QStringLiteral("context")})), QStringLiteral("NO_WINDOW"));
        QCOMPARE(codeOf(session.call(windows, fail, {QStringLiteral("reply")})), QStringLiteral("NO_WINDOW"));

        // A direct call, whose pending reply holds no call.
        IpcRouter& router = session.fixture.router;
        IpcRouter::InvokeOutcome outcome = IpcRouter::InvokeOutcome::Ok;
        QString message;
        router.invoke(windows, fail, {QStringLiteral("nobody")}, &outcome, &message);
        QCOMPARE(outcome, IpcRouter::InvokeOutcome::Denied);
        QVERIFY(!message.contains(QStringLiteral("secret")));
        router.invoke(windows, fail, {QStringLiteral("context")}, &outcome, &message);
        QCOMPARE(outcome, IpcRouter::InvokeOutcome::CallFailed);
    }

    // Undefined is null in JSON, which has nothing to hide.
    void undefinedResultGoesOut()
    {
        Session session;
        QVERIFY(session.start());
        session.locked = true;
        const QJsonObject answer = session.call(QStringLiteral("windows"), QStringLiteral("undefinedValue"));
        QCOMPARE(answer.value(QLatin1String("type")).toString(), QStringLiteral("reply"));
    }

    // Reduced, unlocked while something builds the answer, and locked again:
    // the last word was "not reduced".
    void unlockBetweenTwoLocks()
    {
        Session session;
        QVERIFY(session.start());
        const QString windows = QStringLiteral("windows");
        IpcPendingReply other;
        session.fixture.router.invoke(windows, QStringLiteral("listLater"), {});
        other = std::move(session.windows.replies.back());
        session.windows.replies.clear();
        const std::vector<std::function<QJsonObject()>> builders{
            [&session] {
                return Windows::describe(session.windows.helper.isCallReduced());
            },
            [&other] {
                return Windows::describe(other.isReduced());
            },
            // Asks nobody, and does not have to: the session is unlocked.
            [&session, &windows] {
                return session.fixture.router.invoke(windows, QStringLiteral("listWithoutAsking"), {}).toJsonObject();
            },
        };
        for (const std::function<QJsonObject()>& builder : builders) {
            QJsonObject built;
            session.windows.build = [&session, &builder, &built] {
                session.locked = false;
                built = builder();
                session.locked = true;
                return built;
            };
            session.locked = true;
            QCOMPARE(codeOf(session.call(windows, QStringLiteral("listBuiltElsewhere"))), locked);
            QCOMPARE(built, Windows::describe(false));
        }

        session.windows.duringCall = [&session] {
            QVERIFY(session.windows.replies.back().isReduced());
            session.locked = false;
        };
        session.locked = true;
        QLocalSocket client;
        QVERIFY(connectClient(client, session.fixture.sockPath));
        send(client, makeCallReq(1, windows, QStringLiteral("listLaterAsksInLoop")));
        QTRY_VERIFY(!session.locked);
        session.locked = true;
        QCOMPARE(session.windows.replies.size(), std::size_t(1));
        QVERIFY(!session.windows.replies.front().finish(Windows::describe(false)));
        const QList<QJsonObject> answers = readLines(client, 1);
        QCOMPARE(answers.size(), 1);
        QCOMPARE(codeOf(answers.first()), locked);
    }

    // A target that asks, and gets a part of its answer from a function that
    // does not.
    void functionInsideAReducedCallIsChecked()
    {
        Session session;
        QVERIFY(session.start());
        const QString windows = QStringLiteral("windows");
        const QString through = QStringLiteral("listThroughRouter");
        session.locked = true;
        for (const QString& function : {QStringLiteral("listWithoutAsking"), QStringLiteral("failWithoutAsking")}) {
            const QJsonObject answer = session.call(windows, through, {function});
            QCOMPARE(session.windows.innerOutcome, IpcRouter::InvokeOutcome::Denied);
            QVERIFY(!writeLine(answer).contains("secret"));
        }
        QCOMPARE(session.call(windows, through, {QStringLiteral("list")}).value(QLatin1String("result")).toObject(),
                 Windows::describe(true));
        // "Not reduced" about an allowed function says nothing about the
        // call around it.
        QCOMPARE(session.call(windows, through, {QStringLiteral("countAsking")}).value(QLatin1String("result")).toInt(),
                 2);
    }

    // Two deferred calls share one job, which asks one of them before the
    // unlock, and the other one after it.
    void sharedJobOfTwoDeferredCalls()
    {
        Session session;
        QVERIFY(session.start());
        const QString windows = QStringLiteral("windows");
        session.locked = true;
        QLocalSocket client;
        QVERIFY(connectClient(client, session.fixture.sockPath));
        for (int id = 1; id <= 4; ++id) {
            send(client, makeCallReq(id, windows, QStringLiteral("listLater")));
        }
        std::vector<IpcPendingReply>& replies = session.windows.replies;
        QTRY_COMPARE(replies.size(), std::size_t(4));
        QVERIFY(replies[0].isReduced());
        // The question to another call changes nothing while the lock stays,
        // and neither does a "not reduced" about an allowed function.
        QVERIFY(replies[1].isReduced());
        session.fixture.router.invoke(windows, QStringLiteral("countAsking"), {});
        QVERIFY(replies[0].finish(Windows::describe(true)));

        session.locked = false;
        QVERIFY(!replies[2].isReduced());
        session.locked = true;
        QVERIFY(!replies[1].finish(Windows::describe(false)));
        QVERIFY(!replies[2].finish(Windows::describe(false)));

        // The same when the job calls the router directly.
        QVERIFY(replies[3].isReduced());
        session.locked = false;
        session.fixture.router.invoke(windows, QStringLiteral("listWithoutAsking"), {});
        session.locked = true;
        QVERIFY(!replies[3].finish(Windows::describe(false)));

        const QList<QJsonObject> answers = readLines(client, 4);
        QCOMPARE(answers.size(), 4);
        QCOMPARE(answers.first().value(QLatin1String("result")).toObject(), Windows::describe(true));
        for (qsizetype i = 1; i < answers.size(); ++i) {
            QCOMPARE(codeOf(answers.at(i)), locked);
        }
    }

    // The getters of a JavaScript result ask too.
    void getterOfAResultIsTold()
    {
        Session session;
        QVERIFY(session.start());
        QQmlEngine engine;
        IpcEngine::install(&engine, &session.fixture.router);
        const std::unique_ptr<QObject> theme = create(engine, R"(import PhosphorIpcTest 1.0
IpcTarget {
    id: root
    target: "theme"
    functions: [{ name: "status", lockClass: "reduced" }]
    function status() {
        root.isReduced()
        return { get title() { return root.isReduced() ? "" : "secret" } }
    }
})");
        QVERIFY(theme);
        const QString name = QStringLiteral("theme");
        const QString status = QStringLiteral("status");
        QVERIFY(writeLine(session.call(name, status)).contains("secret"));
        session.locked = true;
        const QJsonObject answer = session.call(name, status);
        QCOMPARE(answer.value(QLatin1String("type")).toString(), QStringLiteral("reply"));
        QVERIFY(!writeLine(answer).contains("secret"));
        // The caller of invoke() reads the result after the call.
        const QVariant direct = session.fixture.router.invoke(name, status, {});
        const QJsonObject reduced{{QStringLiteral("title"), QString()}};
        QCOMPARE(variantToJson(direct).toObject(), reduced);

        // Such an object inside a list of a C++ target.
        QJSEngine::setObjectOwnership(theme.get(), QJSEngine::CppOwnership);
        QJSValue make = engine.evaluate(QStringLiteral(
            "(function(target) { return { get title() { return target.isReduced() ? '' : 'secret' } } })"));
        const QJSValue script = make.call({engine.newQObject(theme.get())});
        QVERIFY(script.isObject());
        session.windows.scripts = {QVariant::fromValue(script)};
        const QString list = QStringLiteral("listOfScripts");
        QCOMPARE(session.call(QStringLiteral("windows"), list).value(QLatin1String("result")).toArray(),
                 QJsonArray{reduced});
        const QVariant directList = session.fixture.router.invoke(QStringLiteral("windows"), list, {});
        QCOMPARE(variantToJson(directList).toArray(), QJsonArray{reduced});
        session.locked = false;
        QVERIFY(writeLine(session.call(QStringLiteral("windows"), list)).contains("secret"));
    }

    // A call without a reply passes the same check, and no answer goes out,
    // whatever becomes of it.
    void callWithoutAReply()
    {
        RouterFixture fixture;
        Windows windows;
        const QString name = QStringLiteral("windows");
        bool locked = true;
        fixture.router.setAccessCheck([&locked](const IpcCallInfo&) {
            return locked ? IpcAccess{IpcAccess::Kind::Deny, QString::fromUtf8(ErrorCode::SessionLocked), {}}
                          : IpcAccess{};
        });
        QVERIFY(fixture.router.registerTarget(name, &windows));
        QVERIFY(fixture.router.start(fixture.sockPath));
        QLocalSocket client;
        QVERIFY(connectClient(client, fixture.sockPath));
        const auto notify = [&](const QString& function, const QJsonArray& args = {}) {
            QJsonObject request = makeCallReq(5, name, function, args);
            request.insert(QStringLiteral("noReply"), true);
            send(client, request);
        };
        // The answers up to the one of a call that gets one.
        const auto answers = [&]() {
            send(client, makeCallReq(9, name, QStringLiteral("nothing")));
            QList<QJsonObject> lines = readLines(client, 1);
            lines.append(readLines(client, 1, 50));
            return lines;
        };
        const QJsonArray id{QStringLiteral("w1")};
        notify(QStringLiteral("close"), id);
        QCOMPARE(answers().size(), 1);
        QCOMPARE(windows.runs, 0);

        locked = false;
        notify(QStringLiteral("close"), id);
        notify(QStringLiteral("close"), {});
        notify(QStringLiteral("failLater"), {QStringLiteral("reply")});
        notify(QStringLiteral("listLater"));
        notify(QStringLiteral("listLater"));
        notify(QStringLiteral("listLater"));
        const QList<QJsonObject> lines = answers();
        QCOMPARE(lines.size(), 1);
        QCOMPARE(lines.first().value(QLatin1String("id")).toInt(), 9);
        QCOMPARE(windows.runs, 1);
        QCOMPARE(windows.replies.size(), std::size_t(4));
        QVERIFY(windows.replies.at(1).isValid());
        QVERIFY(!windows.replies.at(1).finish(1));
        QVERIFY(!windows.replies.at(2).fail(QStringLiteral("no")));
        // The last one is dropped without an answer.
        windows.replies.clear();
        QCOMPARE(answers().size(), 1);

        // Without an id and without "noReply" there is still a reply.
        QJsonObject plain = makeCallReq(0, name, QStringLiteral("count"));
        plain.remove(QStringLiteral("id"));
        send(client, plain);
        QCOMPARE(readLines(client, 1).size(), 1);
        // A value that is no boolean is no call.
        plain.insert(QStringLiteral("noReply"), QStringLiteral("yes"));
        send(client, plain);
        const QList<QJsonObject> wrong = readLines(client, 1);
        QCOMPARE(wrong.size(), 1);
        QCOMPARE(codeOf(wrong.first()), QString::fromUtf8(ErrorCode::MalformedRequest));
        QCOMPARE(windows.runs, 2);
    }

    void deepResultOfADirectCallIsRefused()
    {
        Session session;
        QVERIFY(session.start());
        const QString function = QStringLiteral("nestedWithoutAsking");
        for (const int levels : {1, MaxVariantNesting}) {
            session.locked = true;
            IpcRouter::InvokeOutcome outcome = IpcRouter::InvokeOutcome::Ok;
            QString message;
            QVERIFY(!session.fixture.router.invoke(QStringLiteral("windows"), function, {levels}, &outcome, &message)
                         .isValid());
            QVERIFY(outcome != IpcRouter::InvokeOutcome::Ok);
        }
    }

    // A script object that holds a list property of a C++ object reads it
    // again each time. So Qt does not see that the list holds the object.
    void resultThatContainsItselfFails()
    {
        Session session;
        QQmlEngine engine;
        IpcEngine::install(&engine, &session.fixture.router);
        QVERIFY(session.start());
        ScriptList holder;
        QQmlEngine::setObjectOwnership(&holder, QQmlEngine::CppOwnership);
        const QJSValue object = engine.newObject();
        const QJSValue attach = engine.evaluate(QStringLiteral("(function(o, holder) { o.items = holder.items })"));
        QVERIFY(!attach.call({object, engine.newQObject(&holder)}).isError());
        holder.items = {QVariant::fromValue(object)};
        session.windows.scripts = holder.items;

        const QString windows = QStringLiteral("windows");
        const QString list = QStringLiteral("listOfScripts");
        const QString failed = QString::fromUtf8(ErrorCode::InvocationFailed);
        const QJsonObject answer = session.call(windows, list);
        QCOMPARE(codeOf(answer), failed);
        QVERIFY(answer.value(QLatin1String("message")).toString().contains(QStringLiteral("contains itself")));
        IpcRouter::InvokeOutcome outcome = IpcRouter::InvokeOutcome::Ok;
        QVERIFY(!session.fixture.router.invoke(windows, list, {}, &outcome).isValid());
        QCOMPARE(outcome, IpcRouter::InvokeOutcome::InvokeFailed);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("contains itself, and becomes null")));
        QVERIFY(variantToJson(QVariant::fromValue(object)).isNull());
    }

    void deepResultFails()
    {
        RouterFixture fixture;
        QQmlEngine engine;
        IpcEngine::install(&engine, &fixture.router);
        const std::unique_ptr<QObject> theme = create(engine, R"(import PhosphorIpcTest 1.0
IpcTarget {
    target: "theme"
    function nested(levels: int) {
        let value = 1
        for (let i = 0; i < levels; ++i)
            value = [value]
        return value
    }
})");
        QVERIFY(theme);
        QVERIFY(fixture.router.start(fixture.sockPath));
        const auto call = [&](const QString& function, const QJsonArray& args) {
            QString problem;
            return roundtrip(fixture.sockPath, makeCallReq(1, QStringLiteral("theme"), function, args), &problem)
                .value_or(QJsonObject{{QStringLiteral("problem"), problem}});
        };
        // The converter takes one level, and each list one more.
        QCOMPARE(call(QStringLiteral("nested"), {MaxVariantNesting - 1}).value(QLatin1String("type")).toString(),
                 QStringLiteral("reply"));
        QCOMPARE(codeOf(call(QStringLiteral("nested"), {MaxVariantNesting})),
                 QString::fromUtf8(ErrorCode::InvocationFailed));
    }

    // Past the cap the router itself fails the call, and its text is not
    // private.
    void routerErrorOfAReducedCall()
    {
        Session session;
        QVERIFY(session.start());
        session.locked = true;
        QLocalSocket client;
        QVERIFY(connectClient(client, session.fixture.sockPath));
        for (int i = 0; i <= IpcRouter::MaxPendingCallsPerConnection; ++i) {
            send(client, makeCallReq(i + 1, QStringLiteral("windows"), QStringLiteral("listLater")));
        }
        const QList<QJsonObject> answers = readLines(client, 1);
        QCOMPARE(answers.size(), 1);
        QCOMPARE(codeOf(answers.first()), QString::fromUtf8(ErrorCode::CallFailed));
    }

    // Another object asks while the method runs.
    void helperOfAReducedCallIsTold()
    {
        Session session;
        QVERIFY(session.start());
        const QString windows = QStringLiteral("windows");
        const QString list = QStringLiteral("listThroughHelper");
        QCOMPARE(session.call(windows, list, {false}).value(QLatin1String("result")).toObject(),
                 Windows::describe(false));
        QVERIFY(!session.windows.helperReduced);

        session.locked = true;
        QCOMPARE(session.call(windows, list, {true}).value(QLatin1String("result")).toObject(),
                 Windows::describe(true));
        QVERIFY(session.windows.helperReduced);
        // The question of the helper is not the question of the target.
        session.windows.helperReduced = false;
        QCOMPARE(codeOf(session.call(windows, list, {false})), locked);
        QVERIFY(session.windows.helperReduced);
        QVERIFY(!session.windows.helper.isCallReduced());
    }

    // A slot in a nested event loop of the method asks, on the same object.
    void slotOfANestedLoopIsTold()
    {
        Session session;
        QVERIFY(session.start());
        bool told = false;
        session.windows.duringCall = [&session, &told] {
            QEventLoop loop;
            QTimer::singleShot(0, &loop, [&] {
                told = session.windows.reducedOutsideCall();
                loop.quit();
            });
            loop.exec();
        };
        const QString windows = QStringLiteral("windows");
        const QString list = QStringLiteral("listAfterLock");
        QCOMPARE(session.call(windows, list, {false}).value(QLatin1String("result")).toObject(),
                 Windows::describe(false));
        QVERIFY(!told);
        session.locked = true;
        // The slot does not change the record of the call.
        QCOMPARE(codeOf(session.call(windows, list, {false})), locked);
        QVERIFY(told);
        // Nor does it hide what the method asks itself.
        QCOMPARE(session.call(windows, list, {true}).value(QLatin1String("result")).toObject(),
                 Windows::describe(true));
    }

    // The classes of the application win over those of a QML target.
    void qmlTableDoesNotReplaceTheCppTable()
    {
        Session session;
        QVERIFY(session.start());
        QQmlEngine engine;
        IpcEngine::install(&engine, &session.fixture.router);
        const QString name = QStringLiteral("theme");
        const QByteArray source = R"(import PhosphorIpcTest 1.0
IpcTarget {
    target: "theme"
    functions: [{ name: "mode", lockClass: "allowed" }]
    function mode() { return "dark" }
})";
        IpcRouter& router = session.fixture.router;
        router.setFunctionInfo(name, {{QStringLiteral("mode"), IpcLockClass::Refused}});
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("ignored the table of the target")));
        std::unique_ptr<QObject> theme = create(engine, source);
        QVERIFY(theme);
        session.locked = true;
        QCOMPARE(codeOf(session.call(name, QStringLiteral("mode"))), locked);
        // An empty list does not remove the table either.
        theme->setProperty("functions", QVariantList());
        QCOMPARE(router.functionInfo(name).size(), 1);
        theme.reset();
        QCOMPARE(router.functionInfo(name).size(), 1);
        QVERIFY(router.functionInfo(name).first().lockClass == IpcLockClass::Refused);

        // C++ comes second, and its table stays after the item.
        router.setFunctionInfo(name, {});
        theme = create(engine, source);
        QVERIFY(theme);
        QVERIFY(router.functionInfo(name).first().lockClass == IpcLockClass::Allowed);
        router.setFunctionInfo(name, {{QStringLiteral("mode"), IpcLockClass::Refused}});
        theme.reset();
        QCOMPARE(router.functionInfo(name).size(), 1);
        QVERIFY(router.functionInfo(name).first().lockClass == IpcLockClass::Refused);
    }

    // An application that gives classes and forgets the check.
    void classWithoutACheckWarnsOnce()
    {
        RouterFixture fixture;
        Windows windows;
        const QString name = QStringLiteral("windows");
        QVERIFY(fixture.router.registerTarget(name, &windows));
        fixture.router.setFunctionInfo(name, {{QStringLiteral("count"), IpcLockClass::Refused}});
        QVERIFY(fixture.router.start(fixture.sockPath));
        const QRegularExpression warning(QStringLiteral("has no access check"));
        QTest::failOnWarning(warning);
        fixture.router.invoke(name, QStringLiteral("count"), {});
        QString problem;
        QVERIFY(roundtrip(fixture.sockPath, makeCallReq(1, name, QStringLiteral("list")), &problem));
        QTest::ignoreMessage(QtWarningMsg, warning);
        QVERIFY(roundtrip(fixture.sockPath, makeCallReq(2, name, QStringLiteral("count")), &problem));
        QVERIFY(roundtrip(fixture.sockPath, makeCallReq(3, name, QStringLiteral("count")), &problem));
    }

    // A call that starts reduced, and whose target asks, can answer reduced
    // at any time.
    void deferredReplyThatStartsReduced()
    {
        Session session;
        QVERIFY(session.start());
        session.locked = true;
        QLocalSocket client;
        QVERIFY(connectClient(client, session.fixture.sockPath));
        send(client, makeCallReq(1, QStringLiteral("windows"), QStringLiteral("listLater")));
        send(client, makeCallReq(2, QStringLiteral("windows"), QStringLiteral("listLater")));
        QTRY_COMPARE(session.windows.replies.size(), std::size_t(2));
        std::vector<IpcPendingReply>& replies = session.windows.replies;
        QVERIFY(replies[0].finish(Windows::describe(replies[0].isReduced())));

        // Unlocked, asked, and locked again: the last word was "not reduced".
        session.locked = false;
        QVERIFY(!replies[1].isReduced());
        session.locked = true;
        QVERIFY(!replies[1].finish(Windows::describe(false)));

        const QList<QJsonObject> answers = readLines(client, 2);
        QCOMPARE(answers.size(), 2);
        QCOMPARE(answers.at(0).value(QLatin1String("result")).toObject(), Windows::describe(true));
        QCOMPARE(codeOf(answers.at(1)), locked);
    }

private:
    static std::unique_ptr<QObject> create(QQmlEngine& engine, const QByteArray& source)
    {
        QQmlComponent component(&engine);
        component.setData(source, QUrl());
        std::unique_ptr<QObject> object(component.create());
        if (!object) {
            qWarning("%s", qPrintable(component.errorString()));
        }
        return object;
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIpcAccess)
#include "test_phosphor_ipc_access.moc"
