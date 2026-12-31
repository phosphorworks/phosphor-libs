// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// The channel that passes file descriptors beside the calls. Each test checks
// that the process has as many open descriptors at its end as at its start.

#include "ipctesthelpers.h"

#include <PhosphorIpc/IpcAccess.h>
#include <PhosphorIpc/IpcCallContext.h>
#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/IpcDescriptorChannel.h>
#include <PhosphorIpc/IpcRouter.h>
#include <PhosphorIpc/UniqueFd.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonValue>
#include <QObject>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <dlfcn.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace PhosphorIpc;

namespace {

using SendMessage = ssize_t (*)(int, const msghdr*, int);
const SendMessage s_realSend = reinterpret_cast<SendMessage>(::dlsym(RTLD_NEXT, "sendmsg"));
/// The error of each message that carries a file. Zero: the system sends it.
std::atomic<int> s_errorForFiles = 0;

int openDescriptors()
{
    return static_cast<int>(QDir(QStringLiteral("/proc/self/fd")).entryList(QDir::Files | QDir::System).size());
}

/// The name of each open socket, with its inode number. A new socket gets a new number, also after the old one closed.
QStringList openSockets()
{
    QStringList sockets;
    const QDir open(QStringLiteral("/proc/self/fd"));
    const QStringList numbers = open.entryList(QDir::Files | QDir::System);
    for (const QString& number : numbers) {
        const QString name = QFileInfo(open.filePath(number)).readSymLink();
        if (name.startsWith(QLatin1String("socket:"))) {
            sockets.append(name);
        }
    }
    sockets.sort();
    return sockets;
}

UniqueFd openNull()
{
    return UniqueFd(::open("/dev/null", O_RDONLY | O_CLOEXEC));
}

bool isSameFile(int a, int b)
{
    struct stat first{};
    struct stat second{};
    return ::fstat(a, &first) == 0 && ::fstat(b, &second) == 0 && first.st_dev == second.st_dev
        && first.st_ino == second.st_ino;
}

void expectWarning(const QByteArray& pattern)
{
    QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QString::fromUtf8(pattern)));
}

// A client that does not follow the rules: `bytes` with `count` copies of the
// descriptor.
bool sendRaw(int socket, const QByteArray& bytes, int count, int descriptor)
{
    std::vector<int> descriptors(static_cast<size_t>(count), descriptor);
    QByteArray data = bytes;
    iovec io{data.data(), static_cast<size_t>(data.size())};
    const size_t size = descriptors.size() * sizeof(int);
    std::vector<cmsghdr> control(CMSG_SPACE(size) / sizeof(cmsghdr) + 1);
    msghdr header{};
    header.msg_iov = &io;
    header.msg_iovlen = 1;
    if (count > 0) {
        header.msg_control = control.data();
        header.msg_controllen = CMSG_SPACE(size);
        cmsghdr* const part = CMSG_FIRSTHDR(&header);
        part->cmsg_level = SOL_SOCKET;
        part->cmsg_type = SCM_RIGHTS;
        part->cmsg_len = CMSG_LEN(size);
        std::memcpy(CMSG_DATA(part), descriptors.data(), size);
    }
    return ::sendmsg(socket, &header, MSG_DONTWAIT | MSG_NOSIGNAL) >= 0;
}

UniqueFd connectRaw(const QString& path)
{
    UniqueFd socket(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0));
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const QByteArray bytes = QFile::encodeName(path);
    std::memcpy(address.sun_path, bytes.constData(), static_cast<size_t>(bytes.size()));
    if (::connect(socket.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
        return {};
    }
    return socket;
}

QByteArray rawToken(char digit = 'a')
{
    return QByteArray(32, digit);
}

// A descriptor, and a way to see that no copy of it is open, also not in a
// socket.
class Watched
{
public:
    Watched()
    {
        std::array<int, 2> ends{-1, -1};
        if (::pipe2(ends.data(), O_CLOEXEC | O_NONBLOCK) == 0) {
            m_read.reset(ends[0]);
            m_write.reset(ends[1]);
        }
    }
    int get() const
    {
        return m_write.get();
    }
    void closeOwn()
    {
        m_write.reset();
    }
    bool isClosed() const
    {
        char byte = 0;
        return ::read(m_read.get(), &byte, 1) == 0;
    }

private:
    UniqueFd m_read;
    UniqueFd m_write;
};

// A target that takes one descriptor, and tells its size.
class Image : public QObject, protected IpcCallContext
{
    Q_OBJECT
public:
    explicit Image(IpcDescriptorServer* server)
        : m_server(server)
    {
    }
    Q_INVOKABLE int size(const QString& token)
    {
        const std::vector<UniqueFd> descriptors = m_server->take(token, connectionPid());
        struct stat info{};
        return descriptors.size() == 1 && ::fstat(descriptors.front().get(), &info) == 0
            ? static_cast<int>(info.st_size)
            : -1;
    }

private:
    IpcDescriptorServer* const m_server;
};

} // namespace

/// The libraries call this one in place of the one of the system.
extern "C" __attribute__((visibility("default"))) ssize_t sendmsg(int socket, const msghdr* message, int flags)
{
    const int error = message->msg_controllen > 0 ? s_errorForFiles.load() : 0;
    if (error != 0) {
        errno = error;
        return -1;
    }
    return s_realSend(socket, message, flags);
}

class TestPhosphorIpcDescriptors : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init()
    {
#ifndef Q_OS_LINUX
        QSKIP("only Linux gives the process of a connection");
#endif
        // Those that a test does not expect, and a second one about the same.
        QTest::failOnWarning(QRegularExpression(QStringLiteral("PhosphorIpc::IpcDescriptor")));
        m_openAtStart = openDescriptors();
        m_dir = std::make_unique<QTemporaryDir>();
        m_path = QDir(m_dir->path()).filePath(QStringLiteral("fd.sock"));
        m_server = std::make_unique<IpcDescriptorServer>();
        QVERIFY(m_server->listen(m_path));
        m_client = std::make_unique<IpcDescriptorClient>(m_path);
        m_null = openNull();
        QVERIFY(m_null.isValid());
    }

    void cleanup()
    {
#ifdef Q_OS_LINUX
        m_client.reset();
        m_server.reset();
        m_null.reset();
        QVERIFY(!QFileInfo::exists(m_path));
        m_dir.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(openDescriptors(), m_openAtStart);
#endif
    }

    void uniqueFd()
    {
        const int number = m_null.get();
        UniqueFd moved = std::move(m_null);
        QCOMPARE(moved.get(), number);
        QVERIFY(!m_null.isValid());
        m_null = std::move(moved);
        QVERIFY(!moved.isValid());
        QCOMPARE(m_null.release(), number);
        QVERIFY(::fcntl(number, F_GETFD) >= 0);
        m_null.reset(number);
        m_null.reset();
        QVERIFY(::fcntl(number, F_GETFD) < 0);
    }

    void descriptorsArrive()
    {
        std::array<UniqueFd, 4> files;
        std::array<int, 4> numbers{};
        for (size_t i = 0; i < files.size(); ++i) {
            const QString path = QDir(m_dir->path()).filePath(QString::number(i));
            files[i].reset(::open(QFile::encodeName(path).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600));
            numbers[i] = files[i].get();
        }
        const QString token = m_client->send(numbers);
        QCOMPARE(token.size(), 32);
        // No event loop ran.
        const std::vector<UniqueFd> taken = m_server->take(token, ::getpid());
        QCOMPARE(taken.size(), 4);
        for (size_t i = 0; i < files.size(); ++i) {
            QVERIFY(isSameFile(taken[i].get(), numbers[i]));
            QVERIFY(::fcntl(taken[i].get(), F_GETFD) & FD_CLOEXEC);
        }
        // Only one time.
        QVERIFY(m_server->take(token, ::getpid()).empty());
        // Another token each time.
        const QString first = send();
        const QString second = send();
        QVERIFY(first != second);
        QCOMPARE(m_server->take(first, ::getpid()).size(), 1);
        QCOMPARE(m_server->take(second, ::getpid()).size(), 1);
    }

    void wrongTokenOrProcess()
    {
        const QString token = send();
        QVERIFY(!token.isEmpty());
        QVERIFY(m_server->take(QString(), ::getpid()).empty());
        QVERIFY(m_server->take(QString(32, QLatin1Char('0')), ::getpid()).empty());
        QVERIFY(m_server->take(token, 0).empty());
        QVERIFY(m_server->take(token, ::getppid()).empty());
        QCOMPARE(m_server->take(token, ::getpid()).size(), 1);
    }

    // What a process sent before its end still arrives, and only a call of
    // that process gets it.
    void clientThatDies()
    {
        const pid_t child = ::fork();
        QVERIFY(child >= 0);
        if (child == 0) {
            // Only calls that need no lock of another thread. The connection
            // must be one of this process.
            const UniqueFd socket = connectRaw(m_path);
            const bool ok = socket.isValid() && sendRaw(socket.get(), rawToken(), 1, m_null.get());
            ::_exit(ok ? 0 : 1);
        }
        int status = 0;
        QCOMPARE(::waitpid(child, &status, 0), child);
        QVERIFY(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        const QString token = QString::fromLatin1(rawToken());
        QVERIFY(m_server->take(token, ::getpid()).empty());
        // The connection ended, and its message stays.
        QTest::qWait(50);
        QCOMPARE(m_server->take(token, child).size(), 1);
    }

    void messageOverTheLimit()
    {
        const std::array<int, 5> five{m_null.get(), m_null.get(), m_null.get(), m_null.get(), m_null.get()};
        expectWarning("a message takes 1 to 4 descriptors, got 5");
        QVERIFY(m_client->send(five).isEmpty());
        expectWarning("a message takes 1 to 4 descriptors, got 0");
        QVERIFY(m_client->send({}).isEmpty());

        const UniqueFd raw = connectRaw(m_path);
        QVERIFY(raw.isValid());
        const int before = openDescriptors();
        const auto take = [this](char digit) {
            return m_server->take(QString::fromLatin1(rawToken(digit)), ::getpid()).size();
        };
        QVERIFY(sendRaw(raw.get(), rawToken('a'), 5, m_null.get()));
        QVERIFY(sendRaw(raw.get(), rawToken('b'), 200, m_null.get()));
        QVERIFY(sendRaw(raw.get(), rawToken('c'), 0, -1));
        QVERIFY(sendRaw(raw.get(), rawToken('d') + 'd', 1, m_null.get()));
        QVERIFY(sendRaw(raw.get(), "e", 1, m_null.get()));
        QVERIFY(sendRaw(raw.get(), QByteArray(1000, 'g'), 1, m_null.get()));
        QVERIFY(sendRaw(raw.get(), rawToken('f'), 4, m_null.get()));
        expectWarning("there are more than 4");
        QCOMPARE(take('a'), 0);
        // The connection of the server, and nothing else.
        QCOMPARE(openDescriptors(), before + 1);
        expectWarning("without a token or a descriptor");
        QCOMPARE(take('c'), 0);
        // And the connection still works.
        QCOMPARE(take('f'), 4);
        QCOMPARE(openDescriptors(), before + 1);
    }

    // The calls of these messages failed before take(). They do not keep back
    // the next one.
    void messagesThatNobodyTakes_data()
    {
        QTest::addColumn<bool>("runsLoop");
        QTest::newRow("at once") << false;
        QTest::newRow("after the event loop") << true;
    }

    void messagesThatNobodyTakes()
    {
        QFETCH(bool, runsLoop);
        Watched watched;
        const int number = watched.get();
        for (int i = 0; i < 40; ++i) {
            QVERIFY(!m_client->send({&number, 1}).isEmpty());
        }
        watched.closeOwn();
        if (runsLoop) {
            QTest::qWait(100);
        }
        QVERIFY(!watched.isClosed());
        const QString token = send();
        // A wrong token closes nothing.
        QVERIFY(m_server->take(QString(32, QLatin1Char('0')), ::getpid()).empty());
        QVERIFY(!watched.isClosed());
        QCOMPARE(m_server->take(token, ::getpid()).size(), 1);
        QVERIFY(watched.isClosed());
    }

    // The same with a router that refuses the calls until the socket of the
    // client is full. The next calls work when the time of the messages ends.
    void refusedCalls()
    {
        IpcRouter router;
        Image image(m_server.get());
        const QString name = QStringLiteral("image");
        QVERIFY(router.registerTarget(name, &image));
        bool isLocked = true;
        router.setAccessCheck([&isLocked](const IpcCallInfo&) {
            return isLocked ? IpcAccess{.kind = IpcAccess::Kind::Deny} : IpcAccess{};
        });
        const QString path = QDir(m_dir->path()).filePath(QStringLiteral("ipc.sock"));
        QVERIFY(router.start(path));
        IpcClient client;
        QVERIFY(client.connectToServer(path));
        int answers = 0;
        int good = 0;
        const auto call = [&](const QString& token) {
            client.call(name, QStringLiteral("size"), QJsonArray{token}, [&](const IpcReply& reply) {
                ++answers;
                good += reply.result == QJsonValue(0) ? 1 : 0;
            });
        };
        expectWarning("cannot send to");
        int calls = 0;
        for (bool isFull = false; !isFull && calls < 1000; ++calls) {
            const QString token = send();
            isFull = token.isEmpty();
            call(token);
        }
        QVERIFY2(calls < 1000, qPrintable(QString::number(calls)));
        QTRY_COMPARE(answers, calls);
        QCOMPARE(good, 0);
        isLocked = false;
        expectWarning("no call took them in 2000 ms");
        QString token;
        QTRY_VERIFY_WITH_TIMEOUT(!(token = send()).isEmpty(), 15000);
        call(token);
        for (int i = 1; i < 50; ++i) {
            call(send());
            QTest::qWait(5);
        }
        QTRY_COMPARE(answers, calls + 50);
        QCOMPARE(good, 50);
    }

    // A full socket is empty again after the time of one message, also when its
    // client is gone.
    void fullSocketOfAClientThatEnds()
    {
        Watched watched;
        const int number = watched.get();
        expectWarning("cannot send to");
        int sent = 0;
        while (sent < 100000 && !m_client->send({&number, 1}).isEmpty()) {
            ++sent;
        }
        QVERIFY2(sent > 0 && sent < 100000, qPrintable(QString::number(sent)));
        m_client = std::make_unique<IpcDescriptorClient>(m_path);
        watched.closeOwn();
        expectWarning("no call took them in 2000 ms");
        QElapsedTimer time;
        time.start();
        QTRY_VERIFY_WITH_TIMEOUT(watched.isClosed(), 15000);
        QVERIFY2(time.elapsed() >= 1900 && time.elapsed() < 8000, qPrintable(QString::number(time.elapsed())));
    }

    // Each token that send() gives is good, also when the server is busy for
    // a while.
    void burst_data()
    {
        QTest::addColumn<int>("count");
        QTest::newRow("1 descriptor") << 1;
        QTest::newRow("4 descriptors") << 4;
    }

    void burst()
    {
        QFETCH(int, count);
        const std::vector<int> numbers(static_cast<size_t>(count), m_null.get());
        std::vector<QString> tokens;
        for (int i = 0; i < 30; ++i) {
            tokens.push_back(m_client->send(numbers));
            QVERIFY(!tokens.back().isEmpty());
        }
        for (const QString& token : tokens) {
            QCOMPARE(m_server->take(token, ::getpid()).size(), count);
        }
    }

    // A client of this library fills its socket before the limit of the server.
    // Another one can have a larger buffer.
    void tooManyMessages()
    {
        int sent = 0;
        expectWarning("cannot send to");
        while (sent < 1000 && !send().isEmpty()) {
            ++sent;
        }
        QVERIFY2(sent >= 35 && sent < 128, qPrintable(QString::number(sent)));
        m_client.reset();

        Watched watched;
        const UniqueFd raw = connectRaw(m_path);
        QVERIFY(raw.isValid());
        const int size = 1 << 20;
        QVERIFY(::setsockopt(raw.get(), SOL_SOCKET, SO_SNDBUF, &size, sizeof size) == 0);
        for (int i = 0; i < 128; ++i) {
            QVERIFY(sendRaw(raw.get(), rawToken('b'), 1, watched.get()));
        }
        QVERIFY(m_server->take(QString::fromLatin1(rawToken('c')), ::getpid()).empty());
        watched.closeOwn();
        expectWarning("closed a connection of process [0-9]+, which had 128 messages");
        QElapsedTimer time;
        time.start();
        QTRY_VERIFY(watched.isClosed());
        QVERIFY2(time.elapsed() < 1500, qPrintable(QString::number(time.elapsed())));
        QVERIFY(!sendRaw(raw.get(), rawToken('c'), 1, m_null.get()));
    }

    // The search can miss a message of zero length, and must not give the
    // descriptors of another token then.
    void emptyMessage()
    {
        const UniqueFd raw = connectRaw(m_path);
        QVERIFY(raw.isValid());
        QFile second(QDir(m_dir->path()).filePath(QStringLiteral("second")));
        QVERIFY(second.open(QIODevice::ReadWrite));
        QVERIFY(sendRaw(raw.get(), QByteArray(), 1, m_null.get()));
        QVERIFY(sendRaw(raw.get(), rawToken('a'), 1, m_null.get()));
        QVERIFY(sendRaw(raw.get(), rawToken('b'), 1, second.handle()));
        for (int i = 0; i < 3; ++i) {
            for (const UniqueFd& descriptor : m_server->take(QString::fromLatin1(rawToken('b')), ::getpid())) {
                QVERIFY(isSameFile(descriptor.get(), second.handle()));
            }
        }
    }

    // The messages of one client do not hide those of another one.
    void burstOfTwoClients()
    {
        const int number = m_null.get();
        IpcDescriptorClient other(m_path);
        std::vector<QString> tokens;
        tokens.push_back(send());
        for (int i = 0; i < 20; ++i) {
            tokens.push_back(other.send({&number, 1}));
        }
        for (int i = 0; i < 20; ++i) {
            tokens.push_back(send());
        }
        tokens.push_back(other.send({&number, 1}));
        for (const QString& token : tokens) {
            QVERIFY(!token.isEmpty());
            QCOMPARE(m_server->take(token, ::getpid()).size(), 1);
        }
    }

    // The messages in the socket keep it ready to read. The server must not
    // look at it again and again.
    void waitingServerIsIdle()
    {
        Watched watched;
        const int number = watched.get();
        for (int i = 0; i < 30; ++i) {
            QVERIFY(!m_client->send({&number, 1}).isEmpty());
        }
        watched.closeOwn();
        const std::clock_t start = std::clock();
        QTest::qWait(1000);
        const double used = static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC;
        QVERIFY2(used < 0.4, qPrintable(QString::number(used)));
        expectWarning("no call took them in 2000 ms");
        QTRY_VERIFY_WITH_TIMEOUT(watched.isClosed(), 15000);
        QCOMPARE(m_server->take(send(), ::getpid()).size(), 1);
    }

    void descriptorsCloseAfterTheirTime()
    {
        Watched first;
        Watched second;
        const int firstNumber = first.get();
        const int secondNumber = second.get();
        QVERIFY(!m_client->send({&firstNumber, 1}).isEmpty());
        first.closeOwn();
        QElapsedTimer firstTime;
        firstTime.start();
        QTest::qWait(1000);
        QVERIFY(!m_client->send({&secondNumber, 1}).isEmpty());
        second.closeOwn();
        QElapsedTimer secondTime;
        secondTime.start();
        expectWarning("no call took them in 2000 ms");
        QTRY_VERIFY_WITH_TIMEOUT(first.isClosed(), 15000);
        QVERIFY2(firstTime.elapsed() >= 1900, qPrintable(QString::number(firstTime.elapsed())));
        // The end of the first one does not take the second one with it.
        QTRY_VERIFY_WITH_TIMEOUT(second.isClosed(), 15000);
        QVERIFY2(secondTime.elapsed() >= 1900, qPrintable(QString::number(secondTime.elapsed())));
    }

    void fullSocketDoesNotBlock()
    {
        QElapsedTimer time;
        time.start();
        std::vector<QString> tokens;
        const auto fill = [&] {
            for (QString token = send(); !token.isEmpty() && tokens.size() < 100000; token = send()) {
                tokens.push_back(token);
            }
            return tokens.size();
        };
        expectWarning("cannot send to");
        const size_t sent = fill();
        QVERIFY2(sent > 0 && sent < 100000, qPrintable(QString::number(sent)));
        // One warning until the next success.
        QVERIFY(send().isEmpty());
        QVERIFY(time.elapsed() < 5000);
        // None of the messages that the client sent is lost.
        for (const QString& token : tokens) {
            QCOMPARE(m_server->take(token, ::getpid()).size(), 1);
        }
        // The server goes with all of the next ones unread.
        tokens.clear();
        expectWarning("cannot send to");
        QVERIFY(fill() > 0);
    }

    void tooManyConnections()
    {
        std::vector<UniqueFd> connections;
        for (int i = 0; i < 17; ++i) {
            connections.push_back(connectRaw(m_path));
            QVERIFY(connections.back().isValid());
        }
        expectWarning("refused a connection of process [0-9]+, which has 16 already");
        QVERIFY(m_server->take(QString(), ::getpid()).empty());
        // The end of the old ones makes a place at once.
        connections.clear();
        QCOMPARE(m_server->take(send(), ::getpid()).size(), 1);
    }

    void noFreeDescriptor()
    {
        rlimit limit{};
        QVERIFY(::getrlimit(RLIMIT_NOFILE, &limit) == 0);
        const QString token = send();
        // The next number is over the limit, so accept() fails.
        const UniqueFd next = openNull();
        rlimit low = limit;
        low.rlim_cur = static_cast<rlim_t>(next.get());
        QVERIFY(::setrlimit(RLIMIT_NOFILE, &low) == 0);
        expectWarning("cannot accept a client");
        const bool isEmpty = m_server->take(token, ::getpid()).empty();
        const bool isRestored = ::setrlimit(RLIMIT_NOFILE, &limit) == 0;
        QVERIFY(isRestored);
        QVERIFY(isEmpty);
        // The message still waits, and the event loop reads it.
        const int before = openDescriptors();
        QTRY_VERIFY(openDescriptors() > before);
        QCOMPARE(m_server->take(token, ::getpid()).size(), 1);
    }

    // The kernel refuses a message when the programs of the user have more
    // descriptors on their way than one program may open.
    void tooManyDescriptorsOnTheirWay()
    {
        QCOMPARE(m_server->take(send(), ::getpid()).size(), 1);
        const QStringList connected = openSockets();
        // The client and the two of the server.
        QVERIFY(connected.size() >= 3);
        s_errorForFiles = ETOOMANYREFS;
        const auto restore = qScopeGuard([] {
            s_errorForFiles = 0;
        });
        // The text of the system, in the language of the user.
        const std::string reason = std::generic_category().message(ETOOMANYREFS);
        expectWarning("cannot send to .*: " + QRegularExpression::escape(QString::fromStdString(reason)).toUtf8());
        QVERIFY(send().isEmpty());
        // One warning until the next success.
        QVERIFY(send().isEmpty());
        s_errorForFiles = 0;
        // The connection stays.
        QCOMPARE(openSockets(), connected);
        QCOMPARE(m_server->take(send(), ::getpid()).size(), 1);
    }

    void serverRestarts()
    {
        QCOMPARE(m_server->take(send(), ::getpid()).size(), 1);
        m_server.reset();
        expectWarning("cannot send to");
        QVERIFY(send().isEmpty());
        m_server = std::make_unique<IpcDescriptorServer>();
        QVERIFY(m_server->listen(m_path));
        QCOMPARE(m_server->take(send(), ::getpid()).size(), 1);
        // The client sees no failure when the new server is there already.
        m_server.reset();
        m_server = std::make_unique<IpcDescriptorServer>();
        QVERIFY(m_server->listen(m_path));
        QCOMPARE(m_server->take(send(), ::getpid()).size(), 1);
    }

    void socketFile()
    {
        QCOMPARE(QFileInfo(m_path).permissions()
                     & (QFile::ReadGroup | QFile::WriteGroup | QFile::ReadOther | QFile::WriteOther | QFile::ExeGroup
                        | QFile::ExeOther),
                 QFile::Permissions());
        expectWarning("listens already");
        QVERIFY(!m_server->listen(m_path));
        // A server that runs keeps its path.
        IpcDescriptorServer second;
        expectWarning("the path is in use");
        QVERIFY(!second.listen(m_path));
        QCOMPARE(m_server->take(send(), ::getpid()).size(), 1);
        expectWarning("not an absolute path");
        QVERIFY(!second.listen(QStringLiteral("a.sock")));
        QVERIFY(second.take(QString(), ::getpid()).empty());
        // The short name of listenPrivately() fits, and this one does not.
        const QString tooLong = QDir(m_dir->path()).filePath(QString(120, QLatin1Char('a')));
        expectWarning("cannot listen on");
        QVERIFY(!second.listen(tooLong));
        QVERIFY(!QFileInfo::exists(tooLong));

        // A server that crashed leaves its file.
        const QString stale = QDir(m_dir->path()).filePath(QStringLiteral("stale.sock"));
        {
            const UniqueFd socket(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0));
            sockaddr_un address{};
            address.sun_family = AF_UNIX;
            const QByteArray bytes = QFile::encodeName(stale);
            std::memcpy(address.sun_path, bytes.constData(), static_cast<size_t>(bytes.size()));
            QVERIFY(::bind(socket.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0);
            QVERIFY(::listen(socket.get(), 1) == 0);
        }
        QVERIFY(second.listen(stale));

        expectWarning("cannot send to '/nonexistent/a.sock'");
        IpcDescriptorClient none(QStringLiteral("/nonexistent/a.sock"));
        const int number = m_null.get();
        QVERIFY(none.send({&number, 1}).isEmpty());
        expectWarning("cannot send to");
        const int wrong = -1;
        QVERIFY(m_client->send({&wrong, 1}).isEmpty());
        QCOMPARE(m_server->take(send(), ::getpid()).size(), 1);
    }

    // The whole way: the descriptors beside a call to a router.
    void withACall()
    {
        IpcRouter router;
        Image image(m_server.get());
        QVERIFY(router.registerTarget(QStringLiteral("image"), &image));
        const QString path = QDir(m_dir->path()).filePath(QStringLiteral("ipc.sock"));
        QVERIFY(router.start(path));
        IpcClient client;
        QVERIFY(client.connectToServer(path));
        QFile file(QDir(m_dir->path()).filePath(QStringLiteral("image")));
        QVERIFY(file.open(QIODevice::ReadWrite));
        QCOMPARE(file.write("12345"), 5);
        QVERIFY(file.flush());
        const int number = file.handle();
        QList<QJsonValue> results;
        const auto keep = [&results](const IpcReply& reply) {
            results.append(reply.result);
        };
        const QString token = m_client->send({&number, 1});
        client.call(QStringLiteral("image"), QStringLiteral("size"), QJsonArray{token}, keep);
        client.call(QStringLiteral("image"), QStringLiteral("size"), QJsonArray{token}, keep);
        QTRY_COMPARE(results, QList<QJsonValue>({5, -1}));
    }

private:
    QString send()
    {
        const int number = m_null.get();
        return m_client->send({&number, 1});
    }

    int m_openAtStart = 0;
    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_path;
    std::unique_ptr<IpcDescriptorServer> m_server;
    std::unique_ptr<IpcDescriptorClient> m_client;
    UniqueFd m_null;
};

QTEST_GUILESS_MAIN(TestPhosphorIpcDescriptors)
#include "test_phosphor_ipc_descriptors.moc"
