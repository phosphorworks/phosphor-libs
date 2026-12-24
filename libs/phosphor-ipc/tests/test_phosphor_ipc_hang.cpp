// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// A client of a server that takes the connection and then answers nothing, or
// that takes no connection. In a file of its own, because the limits are
// seconds long.

#include "ipctesthelpers.h"

#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/IpcReconnectingClient.h>
#include <PhosphorIpcCli/PhosphorIpcCli.h>

#include <QEventLoop>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1String>
#include <QObject>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QString>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <optional>

using namespace PhosphorIpc;
using PhosphorIpcTests::RawServer;

namespace {

QString target()
{
    return QStringLiteral("t");
}

// Answers the next subscribe. Its id, or 0.
qint64 answerNext(RawServer& server)
{
    const std::optional<QJsonObject> request = server.readRequest();
    const qint64 id = request ? request->value(QLatin1String("id")).toInteger() : 0;
    return id != 0 && server.reply(id, QJsonValue()) ? id : 0;
}

// Until the client takes no request of 200 bytes. The calls past the end are
// lost.
void fillWriteQueue(IpcReconnectingClient& client)
{
    const auto notify = [&client](int count, int size) {
        for (int i = 0; i < count; ++i) {
            client.notify(target(), QStringLiteral("f"), QJsonArray{QString(size, QLatin1Char('a'))});
        }
    };
    // A line has at most 1 MiB, and the queue 16.
    notify(20, 1000 * 1000);
    // The socket takes a part.
    QTest::qWait(100);
    notify(3000, 1000);
    notify(100, 1);
}

} // namespace

class TestPhosphorIpcHang : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void serverThatHangsIsLeft()
    {
        RawServer server;
        QVERIFY(server.listen());
        IpcReconnectingClient client(server.path());
        client.subscribe(target(), QStringLiteral("a"));
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        client.start();
        QVERIFY(server.accept());
        QVERIFY(server.readRequest());
        QTRY_COMPARE_WITH_TIMEOUT(disconnected.size(), 1, 8000);
        const QString reason = disconnected.first().first().toString();
        QVERIFY2(reason.contains(QStringLiteral("did not answer")), qPrintable(reason));
        QCOMPARE(ready.size(), 0);

        // It asks again, and an answer ends the limit.
        QVERIFY(server.accept());
        QVERIFY(answerNext(server) != 0);
        QTRY_COMPARE(ready.size(), 1);
        // So does the end of the subscription before its answer.
        client.unsubscribe(client.subscribe(target(), QStringLiteral("b")));
        QTest::qWait(5500);
        QCOMPARE(disconnected.size(), 1);
    }

    // The client reads no line while a slot runs an event loop.
    void eventLoopInASlotIsNoHang()
    {
        RawServer server;
        QVERIFY(server.listen());
        IpcReconnectingClient client(server.path());
        client.subscribe(target(), QStringLiteral("a"));
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        connect(&client, &IpcReconnectingClient::eventReceived, this, [&client] {
            client.subscribe(target(), QStringLiteral("b"));
            QEventLoop loop;
            QTimer::singleShot(5500, &loop, &QEventLoop::quit);
            loop.exec();
        });
        client.start();
        QVERIFY(server.accept());
        const qint64 id = answerNext(server);
        QVERIFY(id != 0);
        QTRY_COMPARE(ready.size(), 1);
        // The slot runs inside the wait for the second subscribe.
        QVERIFY(server.write(writeLine(buildEvent(id, QJsonArray{1}))));
        QVERIFY(answerNext(server) != 0);
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 2, 8000);
        QCOMPARE(disconnected.size(), 0);
    }

    // The answer has no time to come while the thread of the client is blocked.
    void blockedThreadIsNoHang()
    {
        RawServer server;
        QVERIFY(server.listen());
        IpcReconnectingClient client(server.path());
        client.subscribe(target(), QStringLiteral("a"));
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        client.start();
        QVERIFY(server.accept());
        QVERIFY(answerNext(server) != 0);
        QTRY_COMPARE(ready.size(), 1);
        client.subscribe(target(), QStringLiteral("b"));
        QThread::msleep(5500);
        QVERIFY(answerNext(server) != 0);
        QTRY_COMPARE(ready.size(), 2);
        QCOMPARE(disconnected.size(), 0);
    }

    // A subscribe that the client itself refuses gives a hung server no more
    // time.
    void refusedSubscribeIsNoAnswer()
    {
        RawServer server;
        QVERIFY(server.listen());
        IpcReconnectingClient client(server.path());
        client.subscribe(target(), QStringLiteral("a"));
        client.subscribe(target(), QString());
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        client.start();
        QVERIFY(server.accept());
        QTRY_COMPARE_WITH_TIMEOUT(disconnected.size(), 1, 8000);
    }

    // The socket still takes the calls of the application, which nobody reads.
    void callsToAServerThatHangs()
    {
        RawServer server;
        QVERIFY(server.listen());
        IpcReconnectingClient client(server.path());
        client.subscribe(target(), QStringLiteral("a"));
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        QTimer calls;
        connect(&calls, &QTimer::timeout, this, [&client] {
            client.notify(target(), QStringLiteral("f"), QJsonArray{});
        });
        // The socket takes these calls for some seconds. Each of those seconds
        // must count too, else the client leaves only after 8 seconds or more.
        calls.start(50);
        client.start();
        QVERIFY(server.accept());
        QTRY_COMPARE_WITH_TIMEOUT(disconnected.size(), 1, 7500);
    }

    // The server reads no more, so the subscribe itself never goes out.
    void serverThatStopsReadingIsLeft()
    {
        RawServer server;
        QVERIFY(server.listen());
        IpcReconnectingClient client(server.path());
        client.subscribe(target(), QStringLiteral("a"));
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        client.start();
        QVERIFY(server.accept());
        QVERIFY(answerNext(server) != 0);
        QTRY_COMPARE(ready.size(), 1);
        fillWriteQueue(client);
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression(QStringLiteral("cannot subscribe to 't\\.b+'.*QUEUE_FULL")));
        // Longer than the place that the last calls can leave.
        client.subscribe(target(), QString(500, QLatin1Char('b')));
        QTRY_COMPARE_WITH_TIMEOUT(disconnected.size(), 1, 9000);
    }

    // A server that reads slowly keeps its connection.
    void slowServerIsNoHang()
    {
        RawServer server;
        QVERIFY(server.listen());
        IpcReconnectingClient client(server.path());
        client.subscribe(target(), QStringLiteral("a"));
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        client.start();
        QVERIFY(server.accept());
        QVERIFY(answerNext(server) != 0);
        QTRY_COMPARE(ready.size(), 1);
        fillWriteQueue(client);
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression(QStringLiteral("cannot subscribe to 't\\.b+'.*QUEUE_FULL")));
        client.subscribe(target(), QString(500, QLatin1Char('b')));
        QTest::qWait(100);
        // The subscribe goes out behind the first of the calls that wait.
        for (int i = 0; i < 14; ++i) {
            QVERIFY(server.readRequest());
            QTest::qWait(500);
        }
        QCOMPARE(disconnected.size(), 0);
        // The rest at once, and the answer.
        qint64 id = 0;
        while (id == 0) {
            const std::optional<QJsonObject> request = server.readRequest();
            QVERIFY(request);
            if (request->value(QLatin1String("type")).toString() == QLatin1String("subscribe")) {
                id = request->value(QLatin1String("id")).toInteger();
            }
        }
        QVERIFY(server.reply(id, QJsonValue()));
        QTRY_COMPARE(ready.size(), 2);
        QCOMPARE(disconnected.size(), 0);
    }

    void fullQueue()
    {
#ifndef Q_OS_LINUX
        QSKIP("only Linux makes a client wait for a full queue");
#endif
        RawServer server;
        QVERIFY(server.listen(0));
        QVERIFY(server.holdNextConnection());
        // The program for the command line gives up after 2 seconds.
        QCOMPARE(PhosphorIpcCli::runCommand(QStringLiteral("host ctl"), QStringLiteral("list"), {}, server.path()), 3);

        // The client goes on in another thread.
        QThread thread;
        auto* const client = new IpcClient;
        QSignalSpy connected(client, &IpcClient::connected);
        connect(&thread, &QThread::finished, client, &QObject::deleteLater);
        QVERIFY(client->connectToServer(server.path()));
        QCOMPARE(client->state(), IpcClient::State::Connecting);
        client->moveToThread(&thread);
        thread.start();
        QVERIFY(server.acceptHeld());
        QTRY_COMPARE(connected.size(), 1);
        thread.quit();
        QVERIFY(thread.wait(5000));
    }
};

QTEST_GUILESS_MAIN(TestPhosphorIpcHang)
#include "test_phosphor_ipc_hang.moc"
