// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// The error of a call that a target fails: its code, message and detail,
// over a real socket, from a C++ target, a QML target and a deferred reply.
// Also the detail of the errors that the router makes for an argument.

#include "ipctesthelpers.h"

#include <PhosphorIpc/IpcCallContext.h>
#include <PhosphorIpc/IpcEngine.h>
#include <PhosphorIpc/IpcPendingReply.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcRouter.h>
#include <PhosphorIpc/IpcTarget.h>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QString>
#include <QTest>
#include <QUrl>

#include <memory>
#include <optional>

using namespace PhosphorIpc;
using PhosphorIpcTests::makeCallReq;
using PhosphorIpcTests::roundtrip;
using PhosphorIpcTests::RouterFixture;

namespace {

// Fails each call in the way that the method names.
class Windows : public QObject, protected IpcCallContext
{
    Q_OBJECT
public:
    Q_INVOKABLE int withDetail(const QString& id)
    {
        sendErrorReply(QString::fromUtf8(ErrorCode::NoWindow), QStringLiteral("no window %1").arg(id),
                       {{QStringLiteral("windowId"), id}});
        return 1;
    }
    Q_INVOKABLE void withoutDetail()
    {
        sendErrorReply(QStringLiteral("NOT_PAIRED"), QStringLiteral("pair it first"));
    }
    Q_INVOKABLE void withEmptyCode()
    {
        sendErrorReply(QString(), QStringLiteral("no code"), {{QStringLiteral("a"), 1}});
    }
    // The last error replaces all of the first, the code and the detail too.
    Q_INVOKABLE void replaced()
    {
        sendErrorReply(QStringLiteral("BUSY"), QStringLiteral("first"), {{QStringLiteral("a"), 1}});
        sendErrorReply(QStringLiteral("second"));
    }
    Q_INVOKABLE void deferred(const QString& id)
    {
        IpcPendingReply reply = deferReply();
        reply.fail(QString::fromUtf8(ErrorCode::NoWindow), QStringLiteral("no window %1").arg(id),
                   {{QStringLiteral("windowId"), id}});
    }
    Q_INVOKABLE void deferredThenFailed()
    {
        m_reply = deferReply();
        sendErrorReply(QStringLiteral("CANCELED"), QStringLiteral("stopped"), {{QStringLiteral("by"), 3}});
    }
    Q_INVOKABLE void move(const QString& windowId, int column)
    {
        Q_UNUSED(windowId)
        Q_UNUSED(column)
    }

private:
    IpcPendingReply m_reply;
};

} // namespace

class TestPhosphorIpcErrors : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        qmlRegisterType<IpcTarget>("PhosphorIpcTest", 1, 0, "IpcTarget");
    }

    void cppAndDeferred_data()
    {
        QTest::addColumn<QString>("function");
        QTest::addColumn<QJsonArray>("args");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("message");
        QTest::addColumn<QJsonObject>("detail");
        const QJsonObject window{{QStringLiteral("windowId"), QStringLiteral("w7")}};
        const QJsonArray id{QStringLiteral("w7")};
        QTest::newRow("detail") << QStringLiteral("withDetail") << id << QStringLiteral("NO_WINDOW")
                                << QStringLiteral("no window w7") << window;
        QTest::newRow("no detail") << QStringLiteral("withoutDetail") << QJsonArray() << QStringLiteral("NOT_PAIRED")
                                   << QStringLiteral("pair it first") << QJsonObject();
        QTest::newRow("empty code") << QStringLiteral("withEmptyCode") << QJsonArray() << QStringLiteral("CALL_FAILED")
                                    << QStringLiteral("no code") << QJsonObject{{QStringLiteral("a"), 1}};
        QTest::newRow("replaced") << QStringLiteral("replaced") << QJsonArray() << QStringLiteral("CALL_FAILED")
                                  << QStringLiteral("second") << QJsonObject();
        QTest::newRow("deferred") << QStringLiteral("deferred") << id << QStringLiteral("NO_WINDOW")
                                  << QStringLiteral("no window w7") << window;
        QTest::newRow("deferred, then failed")
            << QStringLiteral("deferredThenFailed") << QJsonArray() << QStringLiteral("CANCELED")
            << QStringLiteral("stopped") << QJsonObject{{QStringLiteral("by"), 3}};
        // The errors of the router name the argument that is wrong.
        QTest::newRow("argument out of range")
            << QStringLiteral("move") << QJsonArray{QStringLiteral("w7"), 1e12} << QStringLiteral("INVALID_ARG")
            << QStringLiteral("arg 1 for 'windows.move': 1000000000000 is out of the range of int")
            << QJsonObject{{QStringLiteral("argument"), QStringLiteral("column")}};
        QTest::newRow("argument of another type")
            << QStringLiteral("move") << QJsonArray{QStringLiteral("w7"), QJsonObject{{QStringLiteral("x"), 1}}}
            << QStringLiteral("INVALID_ARG") << QStringLiteral("arg 1 for 'windows.move': cannot convert ")
            << QJsonObject{{QStringLiteral("argument"), QStringLiteral("column")}};
        QTest::newRow("argument count") << QStringLiteral("move") << QJsonArray{QStringLiteral("w7")}
                                        << QStringLiteral("INVALID_ARG")
                                        << QStringLiteral("argument count mismatch: 'windows.move' expects 2, got 1")
                                        << QJsonObject();
    }

    void cppAndDeferred()
    {
        QFETCH(QString, function);
        QFETCH(QJsonArray, args);
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        Windows windows;
        QVERIFY(fixture.router.registerTarget(QStringLiteral("windows"), &windows));
        QVERIFY(fixture.router.start(fixture.sockPath));
        checkError(fixture, QStringLiteral("windows"), function, args);
    }

    void qmlTarget_data()
    {
        QTest::addColumn<QString>("function");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("message");
        QTest::addColumn<QJsonObject>("detail");
        QTest::newRow("detail") << QStringLiteral("withDetail") << QStringLiteral("NO_WINDOW")
                                << QStringLiteral("no window")
                                << QJsonObject{{QStringLiteral("windowId"), QStringLiteral("w7")},
                                               {QStringLiteral("path"), QJsonArray{1, QStringLiteral("a")}}};
        QTest::newRow("no detail") << QStringLiteral("withoutDetail") << QStringLiteral("BUSY")
                                   << QStringLiteral("in use") << QJsonObject();
        QTest::newRow("message") << QStringLiteral("messageOnly") << QStringLiteral("CALL_FAILED")
                                 << QStringLiteral("failed") << QJsonObject();
    }

    void qmlTarget()
    {
        QFETCH(QString, function);
        RouterFixture fixture;
        QVERIFY(fixture.valid());
        QQmlEngine engine;
        IpcEngine::install(&engine, &fixture.router);
        QQmlComponent component(&engine);
        component.setData(R"(import PhosphorIpcTest 1.0
IpcTarget {
    target: "windows"
    function withDetail() {
        sendError("NO_WINDOW", "no window", { windowId: "w7", path: [1, "a"] })
        return 1
    }
    function withoutDetail() { sendError("BUSY", "in use") }
    function messageOnly() { sendErrorReply("failed") }
})",
                          QUrl());
        const std::unique_ptr<QObject> target(component.create());
        QVERIFY2(target, qPrintable(component.errorString()));
        QVERIFY(fixture.router.start(fixture.sockPath));
        checkError(fixture, QStringLiteral("windows"), function, {});

        // A method of IpcTarget itself is not on the wire.
        QString problem;
        const auto own = roundtrip(
            fixture.sockPath,
            makeCallReq(2, QStringLiteral("windows"), QStringLiteral("sendError"), {QStringLiteral("A"), QString()}),
            &problem);
        QVERIFY2(own, qPrintable(problem));
        QCOMPARE(own->value(QLatin1String("code")).toString(), QString::fromUtf8(ErrorCode::NoSuchFn));
    }

private:
    // Calls the function and compares its error with the row. The row gives
    // the start of the message.
    static void checkError(const RouterFixture& fixture, const QString& target, const QString& function,
                           const QJsonArray& args)
    {
        QFETCH(QString, code);
        QFETCH(QString, message);
        QFETCH(QJsonObject, detail);
        QString problem;
        const auto answer = roundtrip(fixture.sockPath, makeCallReq(5, target, function, args), &problem);
        QVERIFY2(answer, qPrintable(problem));
        QCOMPARE(answer->value(QLatin1String("type")).toString(), QStringLiteral("error"));
        QCOMPARE(answer->value(QLatin1String("id")).toInt(), 5);
        QCOMPARE(answer->value(QLatin1String("code")).toString(), code);
        const QString text = answer->value(QLatin1String("message")).toString();
        QVERIFY2(text.startsWith(message), qPrintable(text));
        // An empty detail is not on the wire.
        QCOMPARE(answer->contains(QLatin1String("detail")), !detail.isEmpty());
        QCOMPARE(answer->value(QLatin1String("detail")).toObject(), detail);
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIpcErrors)
#include "test_phosphor_ipc_errors.moc"
