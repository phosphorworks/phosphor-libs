// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// A client that must miss no change of a server: the query that a subscribe
// runs in one step with it, and IpcReconnectingClient over a restart, the end
// of one subscription and a connection that fell behind.

#include "ipctesthelpers.h"

#include <PhosphorIpc/IpcAccess.h>
#include <PhosphorIpc/IpcCallContext.h>
#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/IpcPendingReply.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcReconnectingClient.h>
#include <PhosphorIpc/IpcRouter.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QLocalSocket>
#include <QObject>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <memory>
#include <optional>
#include <vector>

using namespace PhosphorIpc;
using PhosphorIpcTests::connectClient;
using PhosphorIpcTests::RawServer;
using PhosphorIpcTests::readLines;
using PhosphorIpcTests::RouterFixture;
using PhosphorIpcTests::send;

namespace {

class Counter : public QObject, protected IpcCallContext
{
    Q_OBJECT
public:
    explicit Counter(IpcRouter& router)
        : m_router(router)
    {
    }

    void bump()
    {
        ++value;
        m_router.broadcastEvent(QStringLiteral("counter"), QStringLiteral("changed"), QJsonArray{value});
    }

    Q_INVOKABLE int status()
    {
        lastConnection = connectionId();
        return value;
    }
    // A query that changes the state before it answers.
    Q_INVOKABLE int refreshed(int by)
    {
        for (int i = 0; i < by; ++i) {
            bump();
        }
        return value;
    }
    Q_INVOKABLE void statusLater()
    {
        replies.push_back(deferReply());
    }
    Q_INVOKABLE void broken()
    {
        sendErrorReply(QStringLiteral("UNAVAILABLE"), QStringLiteral("no state"));
    }

    int value = 0;
    quint64 lastConnection = 0;
    std::vector<IpcPendingReply> replies;

Q_SIGNALS:
    void changed(int value);

private:
    IpcRouter& m_router;
};

QString counterName()
{
    return QStringLiteral("counter");
}

QString changedName()
{
    return QStringLiteral("changed");
}

// A server at a path, which a test starts and ends.
struct Server
{
    explicit Server(const QString& path)
        : isUp(router.registerTarget(counterName(), &counter) && router.start(path))
    {
    }
    IpcRouter router;
    Counter counter{router};
    bool isUp;
};

QJsonObject subscribeWithQuery(qint64 id, const QJsonValue& query)
{
    return {{QStringLiteral("type"), QStringLiteral("subscribe")},
            {QStringLiteral("id"), id},
            {QStringLiteral("target"), counterName()},
            {QStringLiteral("signal"), changedName()},
            {QStringLiteral("query"), query}};
}

QJsonObject query(const QString& fn, const QJsonArray& args = {})
{
    return {{QStringLiteral("fn"), fn}, {QStringLiteral("args"), args}};
}

QString codeOf(const QList<QJsonObject>& lines)
{
    return lines.isEmpty() ? QStringLiteral("no answer") : lines.first().value(QLatin1String("code")).toString();
}

} // namespace

class TestPhosphorIpcReconnect : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // The state changes all the time, and clients subscribe in between.
    // Each has the state of the query and then every later one, one time.
    void queryAndEventsHaveEachChangeOneTime()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        QTimer changes;
        connect(&changes, &QTimer::timeout, &server.counter, [&server] {
            server.counter.bump();
            server.counter.bump();
        });
        changes.start(0);
        for (int round = 0; round < 50; ++round) {
            IpcClient client;
            QList<int> seen;
            connect(&client, &IpcClient::eventReceived, &client,
                    [&seen](qint64, const QString&, const QString&, const QJsonArray& args) {
                        seen.append(args.first().toInt());
                    });
            QVERIFY(client.connectToServer(fixture.sockPath));
            const bool isPlain = round % 2 == 0;
            client.subscribeWithQuery(counterName(), changedName(),
                                      isPlain ? QStringLiteral("status") : QStringLiteral("refreshed"),
                                      isPlain ? QJsonArray() : QJsonArray{3}, [&seen](const IpcReply& reply) {
                                          QVERIFY2(!reply.isError(), qPrintable(reply.errorMessage));
                                          QVERIFY(seen.isEmpty());
                                          seen.append(reply.result.toInt());
                                      });
            QTRY_VERIFY(seen.size() > 10);
            for (qsizetype i = 1; i < seen.size(); ++i) {
                QCOMPARE(seen.at(i), seen.at(i - 1) + 1);
            }
        }
    }

    // On the wire: no event comes ahead of the reply, not even one of the
    // query itself.
    void replyComesBeforeTheEvents()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        QLocalSocket client;
        QVERIFY(connectClient(client, fixture.sockPath));
        send(client, subscribeWithQuery(1, query(QStringLiteral("refreshed"), {3})));
        QTRY_VERIFY(server.router.hasSubscribers(counterName(), changedName()));
        server.counter.bump();
        const QList<QJsonObject> lines = readLines(client, 2);
        QCOMPARE(lines.size(), 2);
        QCOMPARE(lines.at(0).value(QLatin1String("result")).toInt(), 3);
        QCOMPARE(lines.at(1).value(QLatin1String("args")).toArray(), QJsonArray{4});
    }

    // The client ends the subscription while its query waits.
    void unsubscribeCancelsADeferredQuery()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        IpcClient client;
        QVERIFY(client.connectToServer(fixture.sockPath));
        QStringList codes;
        const auto take = [&codes](const IpcReply& reply) {
            codes.append(reply.isError() ? reply.errorCode : QStringLiteral("ok"));
        };
        const qint64 id =
            client.subscribeWithQuery(counterName(), changedName(), QStringLiteral("statusLater"), {}, take);
        QTRY_COMPARE(server.counter.replies.size(), std::size_t(1));
        client.unsubscribe(id, take);
        QTRY_COMPARE(codes, QStringList({QString::fromUtf8(ErrorCode::Canceled), QStringLiteral("ok")}));
        QVERIFY(!server.counter.replies.back().finish(1));
        QVERIFY(!server.router.hasSubscribers(counterName(), changedName()));
        client.subscribe(counterName(), changedName(), take);
        QTRY_COMPARE(codes.size(), 3);
        QCOMPARE(codes.last(), QStringLiteral("ok"));
    }

    // The subscription starts when a deferred query answers.
    void deferredQuery()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        QLocalSocket client;
        QVERIFY(connectClient(client, fixture.sockPath));
        send(client, subscribeWithQuery(1, query(QStringLiteral("statusLater"))));
        QTRY_COMPARE(server.counter.replies.size(), std::size_t(1));
        server.counter.bump();
        QVERIFY(!server.router.hasSubscribers(counterName(), changedName()));
        QVERIFY(server.counter.replies.back().finish(server.counter.value));
        server.counter.bump();
        const QList<QJsonObject> lines = readLines(client, 2);
        QCOMPARE(lines.size(), 2);
        QCOMPARE(lines.at(0).value(QLatin1String("result")).toInt(), 1);
        QCOMPARE(lines.at(1).value(QLatin1String("args")).toArray(), QJsonArray{2});

        // The object of the query went, and another one has its name.
        QLocalSocket other;
        QVERIFY(connectClient(other, fixture.sockPath));
        send(other, subscribeWithQuery(1, query(QStringLiteral("statusLater"))));
        QTRY_COMPARE(server.counter.replies.size(), std::size_t(2));
        server.router.unregisterTarget(counterName(), &server.counter);
        Counter second(server.router);
        QVERIFY(server.router.registerTarget(counterName(), &second));
        QVERIFY(!server.counter.replies.back().finish(3));
        QCOMPARE(codeOf(readLines(other, 1)), QString::fromUtf8(ErrorCode::NoSuchTarget));
        QVERIFY(!server.router.hasSubscribers(counterName(), changedName()));
        server.router.stop();
    }

    void queryThatFailsMakesNoSubscription()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        QLocalSocket client;
        QVERIFY(connectClient(client, fixture.sockPath));
        const auto code = [&client](const QJsonValue& value) {
            send(client, subscribeWithQuery(1, value));
            return codeOf(readLines(client, 1));
        };
        const QString malformed = QString::fromUtf8(ErrorCode::MalformedRequest);
        QCOMPARE(code(query(QStringLiteral("broken"))), QStringLiteral("UNAVAILABLE"));
        QCOMPARE(code(query(QStringLiteral("nothing"))), QString::fromUtf8(ErrorCode::NoSuchFn));
        QCOMPARE(code(query(QStringLiteral("refreshed"))), QString::fromUtf8(ErrorCode::InvalidArg));
        QCOMPARE(code(query(QString())), malformed);
        QCOMPARE(code(QStringLiteral("status")), malformed);
        QCOMPARE(code(QJsonObject{{QStringLiteral("fn"), QStringLiteral("status")}, {QStringLiteral("args"), 3}}),
                 malformed);
        // The access check applies, before the query runs.
        server.router.setAccessCheck([](const IpcCallInfo& info) {
            return info.function == QLatin1String("refreshed")
                ? IpcAccess{IpcAccess::Kind::Deny, QString::fromUtf8(ErrorCode::SessionLocked), {}}
                : IpcAccess{};
        });
        QCOMPARE(code(query(QStringLiteral("refreshed"), {1})), QString::fromUtf8(ErrorCode::SessionLocked));
        QCOMPARE(server.counter.value, 0);
        QVERIFY(!server.router.hasSubscribers(counterName(), changedName()));
        server.router.setAccessCheck({});

        // A second subscription is refused before its query runs.
        QCOMPARE(code(QJsonValue()), QString());
        QVERIFY(server.router.hasSubscribers(counterName(), changedName()));
        send(client, subscribeWithQuery(2, query(QStringLiteral("refreshed"), {1})));
        QCOMPARE(codeOf(readLines(client, 1)), malformed);
        QCOMPARE(server.counter.value, 0);

        // IpcClient sends no such query.
        IpcClient strict;
        QVERIFY(strict.connectToServer(fixture.sockPath));
        std::optional<IpcReply> refused;
        strict.subscribeWithQuery(counterName(), changedName(), QString(), {}, [&refused](const IpcReply& reply) {
            refused = reply;
        });
        QTRY_VERIFY(refused.has_value());
        QCOMPARE(refused->errorCode, QString::fromLatin1(ClientErrorCode::InvalidRequest));
    }

    void readyComesAgainAfterARestart()
    {
        RouterFixture fixture;
        IpcReconnectingClient client(fixture.sockPath);
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        QSignalSpy events(&client, &IpcReconnectingClient::eventReceived);
        QVERIFY(client.subscribe(counterName(), changedName()) != 0);
        QStringList codes;
        const auto call = [&] {
            return client.call(counterName(), QStringLiteral("refreshed"), QJsonArray{1},
                               [&codes](const IpcReply& reply) {
                                   codes.append(reply.isError() ? reply.errorCode : QStringLiteral("ok"));
                               });
        };
        client.start();
        client.start();
        QTRY_COMPARE(disconnected.size(), 1);
        QCOMPARE(call(), 0);
        QVERIFY(codes.isEmpty());
        QTRY_COMPARE(codes, QStringList{QString::fromLatin1(ClientErrorCode::NotConnected)});
        // One signal, however often the client tries.
        QTest::qWait(600);
        QCOMPARE(disconnected.size(), 1);

        for (int round = 1; round <= 3; ++round) {
            auto server = std::make_unique<Server>(fixture.sockPath);
            QVERIFY(server->isUp);
            QTRY_COMPARE(ready.size(), round);
            QCOMPARE(disconnected.size(), round);
            codes.clear();
            QVERIFY(call() != 0);
            QTRY_COMPARE(events.size(), round);
            QTRY_COMPARE(codes, QStringList{QStringLiteral("ok")});
            // The value shows that no call of an earlier time ran here.
            QCOMPARE(server->counter.value, 1);
            server.reset();
            QTRY_COMPARE(disconnected.size(), round + 1);
        }
    }

    // The watch, not the timer: that one waits for two seconds more here.
    void newSocketConnectsAtOnce()
    {
        RouterFixture fixture;
        IpcReconnectingClient client(fixture.sockPath);
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        client.start();
        // The attempts are at 0, 250, 750, 1750 and 3750 ms.
        QTest::qWait(1900);
        auto server = std::make_unique<Server>(fixture.sockPath);
        QVERIFY(server->isUp);
        QVERIFY(ready.wait(1000));
        // A restart that the client sees in one turn of its event loop.
        // Without a subscription, the next attempt of the timer is late.
        // A file of the same clock tick can look like the old one.
        QTest::qWait(20);
        server.reset();
        server = std::make_unique<Server>(fixture.sockPath);
        QVERIFY(server->isUp);
        QVERIFY(ready.wait(1000));
    }

    // Nothing to watch: the timer finds the server.
    void directoryThatComesLater()
    {
        const QTemporaryDir dir;
        const QString inner = QDir(dir.path()).filePath(QStringLiteral("inner"));
        const QString path = QDir(inner).filePath(QStringLiteral("test.sock"));
        IpcReconnectingClient client(path);
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        client.start();
        QTest::qWait(50);
        QVERIFY(QDir().mkpath(inner));
        const Server server(path);
        QVERIFY(server.isUp);
        QTRY_COMPARE(ready.size(), 1);
    }

    void readyComesAgainAfterOneSubscriptionEnded()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        IpcReconnectingClient client(fixture.sockPath);
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        QSignalSpy events(&client, &IpcReconnectingClient::eventReceived);
        client.subscribe(counterName(), changedName());
        client.start();
        QTRY_COMPARE(ready.size(), 1);
        // A reload: the target is back before the client knows.
        server.router.unregisterTarget(counterName(), &server.counter);
        QVERIFY(server.router.registerTarget(counterName(), &server.counter));
        QTRY_COMPARE(ready.size(), 2);
        server.counter.bump();
        QTRY_COMPARE(events.size(), 1);

        // It is away for a time, and ready() waits for it.
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("cannot subscribe to 'counter.changed'")));
        server.router.unregisterTarget(counterName(), &server.counter);
        QTest::qWait(400);
        QCOMPARE(ready.size(), 2);
        QVERIFY(server.router.registerTarget(counterName(), &server.counter));
        QTRY_COMPARE(ready.size(), 3);
        server.counter.bump();
        QTRY_COMPARE(events.size(), 2);
        QVERIFY(disconnected.isEmpty());
    }

    void readyComesAgainAfterTheClientFellBehind()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        IpcReconnectingClient client(fixture.sockPath);
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        client.subscribe(counterName(), changedName());
        client.start();
        QTRY_COMPARE(ready.size(), 1);
        // The client reads nothing meanwhile: it is in this thread.
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("closing the connection")));
        const QJsonArray big{QString(1024 * 1024, QLatin1Char('x'))};
        for (int i = 0; i < 40 && server.router.hasSubscribers(counterName(), changedName()); ++i) {
            server.router.broadcastEvent(counterName(), changedName(), big);
        }
        QVERIFY(!server.router.hasSubscribers(counterName(), changedName()));
        QTRY_COMPARE(ready.size(), 2);
        QCOMPARE(disconnected.size(), 1);
        QVERIFY(server.router.hasSubscribers(counterName(), changedName()));
    }

    void handlesShareASubscription()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        IpcReconnectingClient client(fixture.sockPath);
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy events(&client, &IpcReconnectingClient::eventReceived);
        // Without a subscription a connection is ready too.
        client.start();
        QTRY_COMPARE(ready.size(), 1);
        const int first = client.subscribe(counterName(), changedName());
        QTRY_COMPARE(ready.size(), 2);
        const int second = client.subscribe(counterName(), changedName());
        QVERIFY(first != second);
        QCOMPARE(ready.size(), 2);
        QTRY_COMPARE(ready.size(), 3);
        server.counter.bump();
        QTRY_COMPARE(events.size(), 1);
        QCOMPARE(events.first().at(0).toString(), counterName());
        QCOMPARE(events.first().at(2).toJsonArray(), QJsonArray{1});
        client.unsubscribe(first);
        client.unsubscribe(first);
        server.counter.bump();
        QTRY_COMPARE(events.size(), 2);
        client.unsubscribe(second);
        server.counter.bump();
        QTRY_VERIFY(!server.router.hasSubscribers(counterName(), changedName()));
        QCoreApplication::processEvents();
        QCOMPARE(events.size(), 2);

        // A subscription that the server never takes holds back ready(),
        // until it goes.
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("cannot subscribe to 'counter.typo'")));
        const int wrong = client.subscribe(counterName(), QStringLiteral("typo"));
        client.subscribe(counterName(), changedName());
        QTRY_VERIFY(server.router.hasSubscribers(counterName(), changedName()));
        QTest::qWait(400);
        QCOMPARE(ready.size(), 3);
        client.unsubscribe(wrong);
        QTRY_COMPARE(ready.size(), 4);
    }

    void stopAndStart()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        IpcReconnectingClient client(fixture.sockPath);
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        client.subscribe(counterName(), changedName());
        client.start();
        QTRY_COMPARE(ready.size(), 1);
        QString code;
        client.call(counterName(), QStringLiteral("statusLater"), {}, [&code](const IpcReply& reply) {
            code = reply.errorCode;
        });
        client.stop();
        QTRY_COMPARE(code, QString::fromLatin1(ClientErrorCode::ConnectionClosed));
        QTRY_COMPARE(server.router.connectionCount(), 0);
        QTest::qWait(300);
        QCOMPARE(server.router.connectionCount(), 0);
        QVERIFY(disconnected.isEmpty());
        client.start();
        QTRY_COMPARE(ready.size(), 2);
        // Both in one turn of the event loop.
        client.stop();
        client.start();
        QTRY_COMPARE(ready.size(), 3);
        QVERIFY(disconnected.isEmpty());
        QVERIFY(server.router.hasSubscribers(counterName(), changedName()));
    }

    // A slot ends the subscription, over a stop() and a start(), while more
    // of its events wait.
    void noEventAfterAStopInASlot()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        IpcReconnectingClient client(fixture.sockPath);
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        const int handle = client.subscribe(counterName(), changedName());
        int events = 0;
        connect(&client, &IpcReconnectingClient::eventReceived, &client, [&] {
            ++events;
            client.stop();
            client.start();
            client.unsubscribe(handle);
        });
        client.start();
        QTRY_COMPARE(ready.size(), 1);
        for (int i = 0; i < 5; ++i) {
            server.counter.bump();
        }
        QTRY_COMPARE(ready.size(), 2);
        QCOMPARE(events, 1);
        QVERIFY(disconnected.isEmpty());
        QVERIFY(!server.router.hasSubscribers(counterName(), changedName()));
    }

    // The server would refuse the next subscription to the signal.
    void unsubscribeWithAFullWriteQueue()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        IpcReconnectingClient client(fixture.sockPath);
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        const int handle = client.subscribe(counterName(), changedName());
        client.start();
        QTRY_COMPARE(ready.size(), 1);
        // 16 MiB in one turn of the event loop, and then no room for a byte
        // more than what is left.
        bool isFull = false;
        for (int size = 1000 * 1000; size > 0; size /= 2) {
            for (int i = 0; i < 20; ++i) {
                client.call(counterName(), QStringLiteral("nothing"), {QString(size, QLatin1Char('x'))},
                            [&isFull](const IpcReply& reply) {
                                isFull = isFull || reply.errorCode == QLatin1String(ClientErrorCode::WriteQueueFull);
                            });
            }
        }
        client.unsubscribe(handle);
        QTRY_VERIFY(!server.router.hasSubscribers(counterName(), changedName()));
        QVERIFY(isFull);
        client.subscribe(counterName(), changedName());
        QTRY_VERIFY(server.router.hasSubscribers(counterName(), changedName()));
        QVERIFY(disconnected.isEmpty());
    }

    // The server is full: it accepts each connection and closes it.
    void fullServerIsAskedLessAndLess()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        QLocalSocket other;
        QVERIFY(connectClient(other, fixture.sockPath));
        QTRY_COMPARE(server.router.connectionCount(), 1);
        server.router.setMaxConnections(1);
        QSignalSpy refused(&server.router, &IpcRouter::connectionRefused);
        IpcReconnectingClient client(fixture.sockPath);
        client.start();
        // At 0, 250, 750, 1750 ms, and not each 250 ms.
        QTest::qWait(2000);
        QVERIFY(refused.size() >= 2);
        QVERIFY2(refused.size() <= 4, qPrintable(QString::number(refused.size())));
    }

    // A crash leaves the socket file, and a new directory takes the place of
    // the old one.
    void staleSocketAndNewDirectory()
    {
        const QTemporaryDir dir;
        const QString inner = QDir(dir.path()).filePath(QStringLiteral("inner"));
        const QString path = QDir(inner).filePath(QStringLiteral("raw.sock"));
        QVERIFY(QDir().mkpath(inner));
        {
            RawServer crashed;
            QVERIFY(crashed.listen());
            QVERIFY(QFile::rename(crashed.path(), path));
        }
        IpcReconnectingClient client(path);
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        client.start();
        QTest::qWait(300);
        QVERIFY(ready.isEmpty());
        QVERIFY(QDir(inner).removeRecursively());
        QTest::qWait(50);
        QVERIFY(QDir().mkpath(inner));
        const Server server(path);
        QVERIFY(server.isUp);
        QTRY_COMPARE(ready.size(), 1);
    }

    // The client and all that it uses go to another thread.
    void worksInAnotherThread()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        QThread thread;
        auto* const client = new IpcReconnectingClient(fixture.sockPath);
        QSignalSpy ready(client, &IpcReconnectingClient::ready);
        client->moveToThread(&thread);
        connect(&thread, &QThread::started, client, &IpcReconnectingClient::start);
        connect(&thread, &QThread::finished, client, &QObject::deleteLater);
        thread.start();
        QTRY_COMPARE(ready.size(), 1);
        thread.quit();
        QVERIFY(thread.wait(5000));
    }

    // IpcClient keeps a request while it connects, and this client does not.
    void requestsReachTheServer()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        IpcReconnectingClient client(fixture.sockPath);
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy events(&client, &IpcReconnectingClient::eventReceived);
        client.start();
        QTRY_COMPARE(ready.size(), 1);
        QStringList codes;
        const auto take = [&codes](const IpcReply& reply) {
            codes.append(reply.errorCode);
        };

        client.call(counterName(), QStringLiteral("statusLater"), {}, take, 50);
        QTRY_COMPARE(codes, QStringList{QString::fromLatin1(ClientErrorCode::Timeout)});

        client.notify(counterName(), QStringLiteral("refreshed"), QJsonArray{1});
        QTRY_COMPARE(server.counter.value, 1);

        // An event for this connection alone.
        codes.clear();
        client.call(counterName(), QStringLiteral("status"), {}, take);
        QTRY_COMPARE(codes, QStringList{QString()});
        QVERIFY(server.router.sendEvent(server.counter.lastConnection, counterName(), changedName(), QJsonArray{5}));
        QTRY_COMPARE(events.size(), 1);
        QCOMPARE(events.first().at(2).toJsonArray(), QJsonArray{5});

        codes.clear();
        client.setMaxRequestLineBytes(10);
        client.call(counterName(), QStringLiteral("status"), {}, take);
        QTRY_COMPARE(codes, QStringList{QString::fromLatin1(ClientErrorCode::RequestTooLarge)});
    }

    void callWhileTheClientConnectsFails()
    {
#ifndef Q_OS_LINUX
        QSKIP("only Linux makes a client wait for a full queue");
#endif
        RawServer server;
        QVERIFY(server.listen(0));
        // It takes the one place that the kernel has.
        IpcClient first;
        QVERIFY(first.connectToServer(server.path()));
        IpcReconnectingClient client(server.path());
        client.start();
        QString code;
        QCOMPARE(client.call(counterName(), QStringLiteral("status"), {},
                             [&code](const IpcReply& reply) {
                                 code = reply.errorCode;
                             }),
                 0);
        QTRY_COMPARE(code, QString::fromLatin1(ClientErrorCode::NotConnected));
    }

    // A callback can hold an object that uses the client at its end.
    void destroyedWithACallbackThatUsesTheClient()
    {
        RouterFixture fixture;
        Server server(fixture.sockPath);
        QVERIFY(server.isUp);
        auto client = std::make_unique<IpcReconnectingClient>(fixture.sockPath);
        QSignalSpy ready(client.get(), &IpcReconnectingClient::ready);
        client->start();
        QTRY_COMPARE(ready.size(), 1);
        int went = 0;
        const auto hold = [&] {
            return std::shared_ptr<int>(new int(0), [&went, raw = client.get()](int* held) {
                delete held;
                ++went;
                raw->unsubscribe(raw->subscribe(counterName(), changedName()));
                raw->notify(counterName(), QStringLiteral("status"), {});
            });
        };
        client->call(counterName(), QStringLiteral("statusLater"), {}, [held = hold()](const IpcReply&) { });
        client.reset();
        QCOMPARE(went, 1);
        QCoreApplication::processEvents();

        // Without a connection the callbacks wait in the event queue. The
        // end of the first one makes a second call, whose callback ends in
        // the destructor too.
        auto lonely = std::make_unique<IpcReconnectingClient>(fixture.sockPath);
        int inner = 0;
        const auto callAgain = [&inner, raw = lonely.get()](int* held) {
            delete held;
            ++inner;
            raw->call(counterName(), QStringLiteral("status"), {}, [](const IpcReply&) { });
        };
        const auto callWithCallback = [callAgain, raw = lonely.get()](int* held) {
            delete held;
            raw->call(counterName(), QStringLiteral("status"), {},
                      [next = std::shared_ptr<int>(new int(0), callAgain)](const IpcReply&) { });
        };
        lonely->call(counterName(), QStringLiteral("status"), {},
                     [first = std::shared_ptr<int>(new int(0), callWithCallback)](const IpcReply&) { });
        lonely.reset();
        QCOMPARE(inner, 1);
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIpcReconnect)
#include "test_phosphor_ipc_reconnect.moc"
