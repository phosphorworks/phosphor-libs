// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// A server that runs as another user gets nothing. This binary defines
// geteuid() itself, which takes the place of the C library's for the library
// too, so that the server of the test seems to be such a one.

#include "ipctesthelpers.h"

#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/IpcDescriptorChannel.h>
#include <PhosphorIpc/IpcReconnectingClient.h>
#include <PhosphorIpc/SingleInstanceSocket.h>
#include <PhosphorIpcCli/PhosphorIpcCli.h>

#include <QDir>
#include <QLocalServer>
#include <QLocalSocket>
#include <QObject>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

#include <array>
#include <memory>

#include <sys/syscall.h>
#include <unistd.h>

namespace {
bool isOtherUser = false;
}

// Default visibility: the tree builds with -fvisibility=hidden, and a hidden
// symbol is not exported.
extern "C" __attribute__((visibility("default"))) uid_t geteuid() noexcept
{
    return static_cast<uid_t>(::syscall(SYS_geteuid)) + (isOtherUser ? 1 : 0);
}

using namespace PhosphorIpc;

class TestPhosphorIpcOtherUser : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init()
    {
#ifndef Q_OS_LINUX
        QSKIP("only Linux gives the user of a server");
#endif
        isOtherUser = false;
        m_dir = std::make_unique<QTemporaryDir>();
        m_path = QDir(m_dir->path()).filePath(QStringLiteral("a.sock"));
        m_server = std::make_unique<QLocalServer>();
        QVERIFY(m_server->listen(m_path));
    }

    void cleanup()
    {
        isOtherUser = false;
    }

    void clientSendsNothing()
    {
        IpcClient client;
        QSignalSpy connected(&client, &IpcClient::connected);
        QSignalSpy closed(&client, &IpcClient::closed);
        QVERIFY(client.connectToServer(m_path));
        QTRY_COMPARE(connected.size(), 1);
        client.close();
        QTRY_COMPARE(closed.size(), 1);
        QVERIFY(gotNothing());

        isOtherUser = true;
        QVERIFY(client.connectToServer(m_path));
        client.notify(QStringLiteral("t"), QStringLiteral("f"), {});
        QTRY_COMPARE(closed.size(), 2);
        const QString reason = closed.last().first().toString();
        QVERIFY2(reason.contains(QStringLiteral("another user")), qPrintable(reason));
        QCOMPARE(connected.size(), 1);
        QCOMPARE(client.state(), IpcClient::State::Unconnected);
        QVERIFY(gotNothing());
    }

    // What waited for the connection stays here too.
    void requestThatWaitedStays()
    {
        PhosphorIpcTests::RawServer server;
        QVERIFY(server.listen(0));
        QVERIFY(server.holdNextConnection());
        IpcClient client;
        QSignalSpy closed(&client, &IpcClient::closed);
        QVERIFY(client.connectToServer(server.path()));
        QCOMPARE(client.state(), IpcClient::State::Connecting);
        client.notify(QStringLiteral("t"), QStringLiteral("f"), {});
        isOtherUser = true;
        QVERIFY(server.acceptHeld());
        QTRY_COMPARE(closed.size(), 1);
        QVERIFY(!server.readRequest(300));
    }

    void reconnectingClientTellsOneTime()
    {
        isOtherUser = true;
        IpcReconnectingClient client(m_path);
        QSignalSpy ready(&client, &IpcReconnectingClient::ready);
        QSignalSpy disconnected(&client, &IpcReconnectingClient::disconnected);
        client.start();
        QTRY_COMPARE(disconnected.size(), 1);
        QTest::qWait(1000);
        QCOMPARE(disconnected.size(), 1);
        QCOMPARE(ready.size(), 0);
        isOtherUser = false;
        QTRY_COMPARE(ready.size(), 1);
    }

    // In both directions.
    void descriptorsStay()
    {
        const QString path = QDir(m_dir->path()).filePath(QStringLiteral("fd.sock"));
        const std::array<int, 1> input{STDIN_FILENO};
        IpcDescriptorServer server;
        QVERIFY(server.listen(path));
        IpcDescriptorClient client(path);
        isOtherUser = true;
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("the server runs as another user")));
        QVERIFY(client.send(input).isEmpty());
        isOtherUser = false;
        // The first connection carries nothing, and this one carries a message
        // that the server refuses.
        const QString token = client.send(input);
        QVERIFY(!token.isEmpty());
        isOtherUser = true;
        const QRegularExpression refused(QStringLiteral("refused a client that runs as another user"));
        // One warning for both.
        QTest::ignoreMessage(QtWarningMsg, refused);
        QTest::failOnWarning(refused);
        QVERIFY(server.take(token, ::getpid()).empty());
    }

    void laterStartSendsNothing()
    {
        isOtherUser = true;
        SingleInstanceSocket instance(m_path);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("runs as another user")));
        QVERIFY(!instance.activate({QStringLiteral("app")}, QStringLiteral("token")));
        QVERIFY(gotNothing());
    }

    void programSendsNothing()
    {
        isOtherUser = true;
        QCOMPARE(PhosphorIpcCli::runCommand(QStringLiteral("host ctl"), QStringLiteral("list"), {}, m_path), 3);
        QVERIFY(gotNothing());
    }

private:
    // Whether the server has a connection that ended without a byte.
    bool gotNothing()
    {
        if (!m_server->hasPendingConnections() && !m_server->waitForNewConnection(2000)) {
            return false;
        }
        const std::unique_ptr<QLocalSocket> peer(m_server->nextPendingConnection());
        const bool ended = QTest::qWaitFor([&peer] {
            return peer->state() == QLocalSocket::UnconnectedState;
        });
        return ended && peer->readAll().isEmpty();
    }

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<QLocalServer> m_server;
    QString m_path;
};

QTEST_GUILESS_MAIN(TestPhosphorIpcOtherUser)
#include "test_phosphor_ipc_otheruser.moc"
