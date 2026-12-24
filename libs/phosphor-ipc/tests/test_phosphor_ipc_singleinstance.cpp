// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// SingleInstanceSocket: one instance among two that start together, also over
// a socket that a crash left, the arguments of a later start, and a lock that
// a process holds until it exits. A second process is a fork of the test that
// makes no use of the event loop.

#include <PhosphorIpc/SingleInstanceSocket.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <functional>
#include <memory>
#include <thread>

#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

using PhosphorIpc::SingleInstanceSocket;
using Result = SingleInstanceSocket::Result;

namespace {

// Leaves a socket file that nothing listens on, as a crash does.
bool leaveStaleSocket(const QString& path)
{
    const QByteArray name = QFile::encodeName(path);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (name.size() >= qsizetype(sizeof(address.sun_path))) {
        return false;
    }
    std::memcpy(address.sun_path, name.constData(), std::size_t(name.size()));
    const int descriptor = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const bool isBound = ::bind(descriptor, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
    ::close(descriptor);
    return isBound;
}

// Runs `body` in a child process, and gives its process ID.
pid_t runInChild(const std::function<int()>& body)
{
    const pid_t child = ::fork();
    if (child == 0) {
        ::_exit(body());
    }
    return child;
}

// What acquire() gave before main() made the application.
Result resultWithoutApplication = Result::Primary;

int exitCodeOf(pid_t child)
{
    int status = 0;
    ::waitpid(child, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

} // namespace

class TestPhosphorIpcSingleInstance : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void twoStartersOnOneStaleSocket()
    {
        const QTemporaryDir dir;
        for (int round = 0; round < 100; ++round) {
            const QString path = QDir(dir.path()).filePath(QStringLiteral("%1.sock").arg(round));
            QVERIFY(leaveStaleSocket(path));
            std::atomic<int> waiting = 2;
            std::atomic<int> running = 2;
            std::array<Result, 2> results{Result::Error, Result::Error};
            const auto start = [&](std::size_t index) {
                SingleInstanceSocket instance(path);
                --waiting;
                while (waiting > 0) { }
                results[index] = instance.acquire();
                --running;
                // The first one stays until the other one knows its result.
                while (running > 0) {
                    std::this_thread::yield();
                }
            };
            // A QThread has the event dispatcher that a server needs.
            const std::unique_ptr<QThread> other(QThread::create(start, 1));
            other->start();
            start(0);
            other->wait();
            QVERIFY(results[0] != Result::Error && results[1] != Result::Error);
            QVERIFY(results[0] != results[1]);
        }
    }

    void instanceGetsTheArguments()
    {
        const QTemporaryDir dir;
        const QString path = QDir(dir.path()).filePath(QStringLiteral("a.sock"));
        SingleInstanceSocket instance(path);
        QSignalSpy activated(&instance, &SingleInstanceSocket::activated);
        QCOMPARE(instance.acquire(), Result::Primary);
        QCOMPARE(instance.acquire(), Result::Primary);
        const QStringList arguments{QStringLiteral("app"), QStringLiteral("--open"), QStringLiteral("a b\n\u00e9")};
        const pid_t child = runInChild([&] {
            SingleInstanceSocket second(path);
            if (second.acquire() != Result::Secondary) {
                return 1;
            }
            return second.activate(arguments, QStringLiteral("token")) ? 0 : 2;
        });
        QTRY_COMPARE(activated.size(), 1);
        QCOMPARE(exitCodeOf(child), 0);
        QCOMPARE(activated.first().at(0).toStringList(), arguments);
        QCOMPARE(activated.first().at(1).toString(), QStringLiteral("token"));
    }

    // The other process has its answer before the slots run.
    void slowSlotDoesNotHoldTheReply()
    {
        const QTemporaryDir dir;
        const QString path = QDir(dir.path()).filePath(QStringLiteral("a.sock"));
        SingleInstanceSocket instance(path);
        QCOMPARE(instance.acquire(), Result::Primary);
        const pid_t child = runInChild([&] {
            return SingleInstanceSocket(path).activate({}, {}) ? 0 : 1;
        });
        int code = -1;
        connect(&instance, &SingleInstanceSocket::activated, &instance, [&] {
            code = exitCodeOf(child);
        });
        QTRY_COMPARE(code, 0);
    }

    void requestOverTheLimitIsRefused()
    {
        const QTemporaryDir dir;
        const QString path = QDir(dir.path()).filePath(QStringLiteral("a.sock"));
        SingleInstanceSocket instance(path);
        QSignalSpy activated(&instance, &SingleInstanceSocket::activated);
        QCOMPARE(instance.acquire(), Result::Primary);
        bool isTold = true;
        const std::unique_ptr<QThread> other(QThread::create([&] {
            isTold = SingleInstanceSocket(path).activate({QString(2 * 1024 * 1024, QLatin1Char('a'))}, {});
        }));
        other->start();
        QTRY_VERIFY(other->isFinished());
        QVERIFY(!isTold);
        QCOMPARE(activated.size(), 0);
    }

    void acquireNeedsAnApplication()
    {
        QCOMPARE(resultWithoutApplication, Result::Error);
    }

    void errorLeavesTheLock()
    {
        const QTemporaryDir dir;
        const QString path = QDir(dir.path()).filePath(QStringLiteral("a.sock"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        SingleInstanceSocket first(path);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("listen\\(\\) failed")));
        QCOMPARE(first.acquire(), Result::Error);
        QVERIFY(file.remove());
        SingleInstanceSocket second(path);
        QCOMPARE(second.acquire(), Result::Primary);
    }

    void pathMustBeAbsolute()
    {
        for (const QString& path : {QString(), QStringLiteral("a.sock")}) {
            SingleInstanceSocket instance(path);
            const QRegularExpression warning(QStringLiteral("is not an absolute path"));
            QTest::ignoreMessage(QtWarningMsg, warning);
            QCOMPARE(instance.acquire(), Result::Error);
            QTest::ignoreMessage(QtWarningMsg, warning);
            QVERIFY(!instance.activate({}, {}));
            QVERIFY(!QFileInfo::exists(path + QStringLiteral(".lock")));
        }
    }

    // The instance can hold the lock and not listen yet.
    void activateWaitsForTheSocket()
    {
        const QTemporaryDir dir;
        const QString path = QDir(dir.path()).filePath(QStringLiteral("a.sock"));
        SingleInstanceSocket instance(path);
        QSignalSpy activated(&instance, &SingleInstanceSocket::activated);
        const pid_t child = runInChild([&] {
            return SingleInstanceSocket(path).activate({}, {}) ? 0 : 1;
        });
        QTest::qWait(100);
        QCOMPARE(instance.acquire(), Result::Primary);
        QTRY_COMPARE(activated.size(), 1);
        QCOMPARE(exitCodeOf(child), 0);

        // Nothing comes: it gives up.
        SingleInstanceSocket alone(QDir(dir.path()).filePath(QStringLiteral("b.sock")));
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!alone.activate({}, {}));
        QVERIFY(timer.elapsed() >= 1900);
    }

    void lockStaysUntilTheProcessExits()
    {
        const QTemporaryDir dir;
        const QString path = QDir(dir.path()).filePath(QStringLiteral("a.sock"));
        std::array<int, 2> pipe{};
        QCOMPARE(::pipe(pipe.data()), 0);
        const pid_t child = runInChild([&] {
            {
                SingleInstanceSocket instance(path);
                if (instance.acquire() != Result::Primary) {
                    return 1;
                }
            }
            // The object is gone, and the process still saves.
            const char ready = 1;
            if (::write(pipe[1], &ready, 1) != 1) {
                return 1;
            }
            ::pause();
            return 0;
        });
        QVERIFY(child > 0);
        const auto end = qScopeGuard([child] {
            ::kill(child, SIGKILL);
            ::waitpid(child, nullptr, 0);
        });
        // The child has the only other end, so its exit ends the read.
        ::close(pipe[1]);
        char ready = 0;
        const ssize_t count = ::read(pipe[0], &ready, 1);
        ::close(pipe[0]);
        QCOMPARE(count, ssize_t(1));
        SingleInstanceSocket successor(path);
        QCOMPARE(successor.acquire(), Result::Secondary);
        QCOMPARE(successor.acquire(50), Result::Secondary);
        std::thread killer([child] {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            ::kill(child, SIGKILL);
        });
        const Result result = successor.acquire(10000);
        killer.join();
        QCOMPARE(result, Result::Primary);
        // The file is for the next one.
        QVERIFY(QFileInfo::exists(path + QStringLiteral(".lock")));
    }

    void noDirectoryIsAnError()
    {
        const QTemporaryDir dir;
        SingleInstanceSocket instance(QDir(dir.path()).filePath(QStringLiteral("none/a.sock")));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("cannot lock '.*a.sock.lock'")));
        QCOMPARE(instance.acquire(), Result::Error);
    }
};

int main(int argc, char** argv)
{
    // It gives up before it makes a file.
    resultWithoutApplication = SingleInstanceSocket(QStringLiteral("/nonexistent/a.sock")).acquire();
    QCoreApplication app(argc, argv);
    TestPhosphorIpcSingleInstance test;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&test, argc, argv);
}

#include "test_phosphor_ipc_singleinstance.moc"
