// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpc/IpcDescriptorChannel.h>

#include "ipcrouterdetail.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QChar>
#include <QDeadlineTimer>
#include <QFile>
#include <QRandomGenerator>
#include <QSet>
#include <QSocketNotifier>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <system_error>
#include <utility>

#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>

// A message is the token, 32 hexadecimal digits, with the descriptors as
// SCM_RIGHTS. The sockets are of the type SOCK_SEQPACKET: they keep the borders
// of a message, and SO_PEERCRED tells each end who the other one is.
//
// The messages wait in the socket, and the server reads them only to give or
// to close their descriptors. So it holds no descriptor that nobody took, and a
// client that sends too much sees a full socket.

namespace PhosphorIpc {

namespace {

constexpr size_t TokenBytes = 32;
// So a client that connects without an end does not hold the event loop.
constexpr int MaxAcceptsPerTurn = 64;
constexpr int AcceptRetryMs = 200;
// The buffer of a client, which the kernel doubles. A message takes about 768
// bytes of it, so it has a place for about 64. The default can be larger. The
// kernel counts the descriptors in all sockets of a user, and after about 1000
// of them no program of the user can pass one, also not to a Wayland compositor.
constexpr int ClientBufferBytes = 64 * 768 / 2;
// Of one connection. A search walks the queue from its start for each message,
// so a long queue would hold the event loop. A client with the buffer above
// does not reach it.
constexpr int MaxMessagesPerConnection = 128;
// Between two warnings of the server about the same kind of problem, so that a
// client cannot fill the log.
constexpr int WarningPauseMs = 10000;

// The space for the descriptors of one message.
struct Control
{
    alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int) * MaxDescriptorsPerMessage)> bytes{};
};

QString errnoMessage(int error)
{
    return QString::fromStdString(std::generic_category().message(error));
}

// False, with errno, for a path that is too long.
bool socketAddress(const QString& path, sockaddr_un* address)
{
    const QByteArray bytes = QFile::encodeName(path);
    if (static_cast<size_t>(bytes.size()) >= sizeof(address->sun_path)) {
        errno = ENAMETOOLONG;
        return false;
    }
    *address = {};
    address->sun_family = AF_UNIX;
    std::memcpy(address->sun_path, bytes.constData(), static_cast<size_t>(bytes.size()));
    return true;
}

UniqueFd makeSocket()
{
    return UniqueFd(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
}

QByteArray makeToken()
{
    QRandomGenerator* const random = QRandomGenerator::system();
    const std::array<quint64, 2> bits{random->generate64(), random->generate64()};
    return QByteArray(reinterpret_cast<const char*>(bits.data()), sizeof bits).toHex();
}

} // namespace

struct IpcDescriptorServer::Private
{
    // A notifier can be the sender of the signal that runs
    // checkConnections().
    struct StopAndDeleteLater
    {
        void operator()(QSocketNotifier* notifier) const
        {
            notifier->setEnabled(false);
            notifier->deleteLater();
        }
    };
    using Notifier = std::unique_ptr<QSocketNotifier, StopAndDeleteLater>;

    struct Connection
    {
        UniqueFd socket = {};
        qint64 pid = 0;
        // While messages wait: the first `oldMessages` of them close at `end`.
        // The notifier is off for this time, because the socket stays ready to
        // read, and the notifier would use a full core.
        bool isWaiting = false;
        int oldMessages = 0;
        QDeadlineTimer end = {};
        // After the socket, so that it stops before the socket closes.
        Notifier notifier = {};

        Connection() = default;
        Connection(Connection&&) = default;
        // Not the default, which would close the old socket first.
        Connection& operator=(Connection&& other) noexcept
        {
            std::swap(socket, other.socket);
            std::swap(pid, other.pid);
            std::swap(isWaiting, other.isWaiting);
            std::swap(oldMessages, other.oldMessages);
            std::swap(end, other.end);
            std::swap(notifier, other.notifier);
            return *this;
        }
    };
    // What waits in a socket.
    struct Queue
    {
        int count = 0;
        // The position of the message with the token, or -1.
        int position = -1;
        // The client closed the connection.
        bool isEnded = false;
        // The search stopped at MaxMessagesPerConnection.
        bool isTooLong = false;
    };

    explicit Private(IpcDescriptorServer* server)
        : q(server)
        , lifetime(server)
        , acceptRetry(server)
    {
        lifetime.setSingleShot(true);
        connect(&lifetime, &QTimer::timeout, server, [this] {
            checkConnections();
        });
        acceptRetry.setSingleShot(true);
        acceptRetry.setInterval(AcceptRetryMs);
        connect(&acceptRetry, &QTimer::timeout, server, [this] {
            listening.notifier->setEnabled(true);
        });
    }

    void watch(Connection& connection)
    {
        connection.notifier.reset(new QSocketNotifier(connection.socket.get(), QSocketNotifier::Read, q));
        connect(connection.notifier.get(), &QSocketNotifier::activated, q, [this] {
            checkConnections();
        });
    }

    // Accepts the new connections, closes the messages whose time ended, and
    // removes the connections that ended.
    void checkConnections();
    void acceptConnections();
    // Starts or ends the time of the messages, or resets the socket when the
    // connection ended and has none, or has too many.
    void updateConnection(Connection& connection);
    // Looks at the messages, and leaves them in the socket. Without a token it
    // counts all of them, and with one it stops there.
    static Queue look(const Connection& connection, const QByteArray& token = {});
    // Takes the next message out of the socket.
    // Its descriptors. None when it has another token, and, with a warning, when
    // it breaks the rules.
    std::vector<UniqueFd> readMessage(Connection& connection, const QByteArray& token);
    // Takes messages out of the socket, and closes their descriptors.
    static void closeMessages(Connection& connection, int count);

    enum Problem {
        CannotAccept,
        RefusedClient,
        TooManyConnections,
        BadDescriptors,
        BadMessage,
        TooManyMessages,
        NotTaken,
        ProblemCount,
    };
    // Whether the last warning about it is long ago.
    [[nodiscard]] bool canWarn(Problem problem);

    IpcDescriptorServer* const q;
    detail::SocketFile file;
    Connection listening;
    std::vector<Connection> connections;
    // The end of the pause after the last warning.
    std::array<QDeadlineTimer, ProblemCount> warnings;
    // For the connection whose time ends first.
    QTimer lifetime;
    // Until the next try, when the process has no free descriptor for a new
    // connection. The listening socket stays ready then, and its notifier
    // would use a full core.
    QTimer acceptRetry;
};

bool IpcDescriptorServer::Private::canWarn(Problem problem)
{
    QDeadlineTimer& pause = warnings[problem];
    if (!pause.hasExpired()) {
        return false;
    }
    pause.setRemainingTime(WarningPauseMs);
    return true;
}

void IpcDescriptorServer::Private::checkConnections()
{
    acceptConnections();
    int closed = 0;
    qint64 pid = 0;
    qint64 next = -1;
    for (Connection& connection : connections) {
        if (connection.isWaiting && connection.end.hasExpired()) {
            connection.isWaiting = false;
            if (connection.oldMessages > 0) {
                closed += connection.oldMessages;
                pid = connection.pid;
            }
            closeMessages(connection, connection.oldMessages);
        }
        if (!connection.isWaiting) {
            updateConnection(connection);
        }
        if (connection.isWaiting) {
            const qint64 remaining = connection.end.remainingTime();
            next = next < 0 ? remaining : std::min(next, remaining);
        }
    }
    std::erase_if(connections, [](const Connection& connection) {
        return !connection.socket.isValid();
    });
    if (next >= 0) {
        lifetime.start(static_cast<int>(next));
    }
    if (closed > 0 && canWarn(NotTaken)) {
        qWarning(
            "PhosphorIpc::IpcDescriptorServer: closed the descriptors of %d messages, some of process %lld: no call "
            "took them in %d ms",
            closed, static_cast<long long>(pid), DescriptorLifetimeMs);
    }
}

void IpcDescriptorServer::Private::updateConnection(Connection& connection)
{
    const Queue queue = look(connection);
    if (queue.isTooLong && canWarn(TooManyMessages)) {
        qWarning("PhosphorIpc::IpcDescriptorServer: closed a connection of process %lld, which had %d messages",
                 static_cast<long long>(connection.pid), MaxMessagesPerConnection);
    }
    if (queue.isTooLong || (queue.count == 0 && queue.isEnded)) {
        connection.notifier.reset();
        connection.socket.reset();
        return;
    }
    connection.isWaiting = queue.count > 0;
    connection.oldMessages = queue.count;
    if (connection.isWaiting) {
        connection.end = QDeadlineTimer(DescriptorLifetimeMs);
    }
    connection.notifier->setEnabled(!connection.isWaiting);
}

IpcDescriptorServer::Private::Queue IpcDescriptorServer::Private::look(const Connection& connection,
                                                                       const QByteArray& token)
{
    Queue queue;
#ifdef SO_PEEK_OFF
    const int socket = connection.socket.get();
    // With an offset, each recv() with MSG_PEEK goes on after the last one.
    const auto setOffset = [socket](int offset) {
        return ::setsockopt(socket, SOL_SOCKET, SO_PEEK_OFF, &offset, sizeof offset) == 0;
    };
    if (!setOffset(0)) {
        queue.isEnded = true;
        return queue;
    }
    ssize_t offset = 0;
    while (true) {
        std::array<char, TokenBytes> bytes{};
        // With MSG_TRUNC, the size is the one of the whole message.
        const ssize_t size = ::recv(socket, bytes.data(), bytes.size(), MSG_PEEK | MSG_DONTWAIT | MSG_TRUNC);
        if (size < 0 && errno == EINTR) {
            continue;
        }
        if (size <= 0) {
            queue.isEnded = size == 0 || errno != EAGAIN;
            break;
        }
        const bool isWhole = static_cast<size_t>(size) <= bytes.size();
        if (isWhole && token == QByteArrayView(bytes.data(), size)) {
            queue.position = queue.count;
            break;
        }
        ++queue.count;
        if (queue.count == MaxMessagesPerConnection) {
            queue.isTooLong = true;
            break;
        }
        offset += size;
        // Without this, the next one would be the rest of this message.
        if (!isWhole && !setOffset(static_cast<int>(offset))) {
            queue.isEnded = true;
            break;
        }
    }
    setOffset(-1);
#else
    // Another system does not give the process, so there is no connection.
    Q_UNUSED(connection)
    Q_UNUSED(token)
#endif
    return queue;
}

void IpcDescriptorServer::Private::acceptConnections()
{
    for (int i = 0; i < MaxAcceptsPerTurn; ++i) {
        Connection connection;
        connection.socket.reset(::accept4(listening.socket.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
        if (!connection.socket.isValid()) {
            const int error = errno;
            if (error == EINTR || error == ECONNABORTED) {
                continue;
            }
            if (error != EAGAIN && !acceptRetry.isActive()) {
                if (canWarn(CannotAccept)) {
                    qWarning("PhosphorIpc::IpcDescriptorServer: cannot accept a client: %s",
                             qPrintable(errnoMessage(error)));
                }
                listening.notifier->setEnabled(false);
                acceptRetry.start();
            }
            return;
        }
        const detail::PeerCredentials peer = detail::peerCredentials(connection.socket.get());
        if (peer.pid <= 0 || peer.otherUser) {
            if (canWarn(RefusedClient)) {
                qWarning("PhosphorIpc::IpcDescriptorServer: refused a client %s",
                         peer.otherUser ? "that runs as another user" : "whose process is not known");
            }
            continue;
        }
        const auto isFull = [this, &peer] {
            return std::count_if(connections.cbegin(), connections.cend(),
                                 [&peer](const Connection& other) {
                                     return other.pid == peer.pid;
                                 })
                >= MaxConnectionsPerProcess;
        };
        if (isFull()) {
            // The event loop did not see the end of some of them yet.
            std::erase_if(connections, [&peer](const Connection& other) {
                if (other.pid != peer.pid) {
                    return false;
                }
                const Queue queue = look(other);
                return queue.count == 0 && queue.isEnded;
            });
        }
        if (isFull()) {
            if (canWarn(TooManyConnections)) {
                qWarning("PhosphorIpc::IpcDescriptorServer: refused a connection of process %lld, which has %d already",
                         static_cast<long long>(peer.pid), MaxConnectionsPerProcess);
            }
            continue;
        }
        connection.pid = peer.pid;
        watch(connection);
        connections.push_back(std::move(connection));
    }
}

void IpcDescriptorServer::Private::closeMessages(Connection& connection, int count)
{
    for (int i = 0; i < count; ++i) {
        // Without a place for them, the system closes the descriptors.
        char byte = 0;
        while (::recv(connection.socket.get(), &byte, 1, MSG_DONTWAIT) < 0 && errno == EINTR) { }
    }
    connection.oldMessages = std::max(0, connection.oldMessages - count);
}

std::vector<UniqueFd> IpcDescriptorServer::Private::readMessage(Connection& connection, const QByteArray& token)
{
    connection.oldMessages = std::max(0, connection.oldMessages - 1);
    // One byte more than a token, to see a longer message.
    std::array<char, TokenBytes + 1> bytes{};
    iovec io{bytes.data(), bytes.size()};
    Control control;
    msghdr header{};
    header.msg_iov = &io;
    header.msg_iovlen = 1;
    header.msg_control = control.bytes.data();
    header.msg_controllen = control.bytes.size();
    ssize_t size = 0;
    do {
        size = ::recvmsg(connection.socket.get(), &header, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    } while (size < 0 && errno == EINTR);
    std::vector<UniqueFd> descriptors;
    if (size < 0) {
        return descriptors;
    }
    for (cmsghdr* part = CMSG_FIRSTHDR(&header); part; part = CMSG_NXTHDR(&header, part)) {
        if (part->cmsg_level != SOL_SOCKET || part->cmsg_type != SCM_RIGHTS) {
            continue;
        }
        const size_t count = (part->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (size_t i = 0; i < count; ++i) {
            int descriptor = -1;
            std::memcpy(&descriptor, CMSG_DATA(part) + i * sizeof(int), sizeof descriptor);
            descriptors.emplace_back(descriptor);
        }
    }
    const long long pid = connection.pid;
    if (header.msg_flags & MSG_CTRUNC) {
        if (canWarn(BadDescriptors)) {
            qWarning(
                "PhosphorIpc::IpcDescriptorServer: closed the descriptors of a message of process %lld: there are "
                "more than %d, or this process has no free descriptor",
                pid, MaxDescriptorsPerMessage);
        }
        descriptors.clear();
    } else if (token != QByteArrayView(bytes.data(), size)) {
        // The search does not see each message of zero length.
        descriptors.clear();
    } else if (static_cast<size_t>(size) != TokenBytes || descriptors.empty()) {
        if (canWarn(BadMessage)) {
            qWarning(
                "PhosphorIpc::IpcDescriptorServer: ignored a message of process %lld without a token or a descriptor",
                pid);
        }
        descriptors.clear();
    }
    return descriptors;
}

IpcDescriptorServer::IpcDescriptorServer(QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>(this))
{
}

IpcDescriptorServer::~IpcDescriptorServer()
{
    detail::removeSocketFile(d->file);
}

bool IpcDescriptorServer::listen(const QString& socketPath)
{
    Q_ASSERT(thread() == QThread::currentThread());
    if (d->listening.socket.isValid()) {
        qWarning("PhosphorIpc::IpcDescriptorServer: listens already on '%s'", d->file.path.constData());
        return false;
    }
    if (!socketPath.startsWith(QLatin1Char('/'))) {
        qWarning("PhosphorIpc::IpcDescriptorServer: '%s' is not an absolute path", qPrintable(socketPath));
        return false;
    }
    UniqueFd socket = makeSocket();
    if (!socket.isValid()) {
        qWarning("PhosphorIpc::IpcDescriptorServer: cannot make a socket: %s", qPrintable(errnoMessage(errno)));
        return false;
    }
    QString error;
    const auto listenOn = [&socket, &error](const QString& path) {
        sockaddr_un address{};
        if (socketAddress(path, &address)
            && ::bind(socket.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0
            && ::listen(socket.get(), SOMAXCONN) == 0) {
            return true;
        }
        error = errnoMessage(errno);
        return false;
    };
    if (!detail::listenPrivately(socketPath, listenOn, &d->file, &error)) {
        qWarning("PhosphorIpc::IpcDescriptorServer: cannot listen on '%s': %s", qPrintable(socketPath),
                 qPrintable(error));
        return false;
    }
    d->listening.socket = std::move(socket);
    d->watch(d->listening);
    return true;
}

std::vector<UniqueFd> IpcDescriptorServer::take(const QString& token, qint64 connectionPid)
{
    Q_ASSERT(thread() == QThread::currentThread());
    if (!d->listening.socket.isValid()) {
        return {};
    }
    const QByteArray bytes = token.toUtf8();
    d->acceptConnections();
    for (Private::Connection& connection : d->connections) {
        if (connection.pid != connectionPid) {
            continue;
        }
        // Another token must not close the messages that wait.
        const Private::Queue queue = Private::look(connection, bytes);
        if (queue.position < 0) {
            // checkConnections() closes a connection with too many messages.
            continue;
        }
        // The calls of the older messages are over, and did not take them.
        Private::closeMessages(connection, queue.position);
        return d->readMessage(connection, bytes);
    }
    return {};
}

struct IpcDescriptorClient::Private
{
    explicit Private(const QString& socketPath)
        : path(socketPath)
    {
    }

    // False, with the reason in `*error`.
    bool connectToServer(QString* error);
    // Each problem one time until the next success, because a program can call
    // send() for each frame.
    void warn(const QString& problem);

    const QString path;
    UniqueFd socket;
    QSet<QString> warned;
};

bool IpcDescriptorClient::Private::connectToServer(QString* error)
{
    socket = makeSocket();
    sockaddr_un address{};
    // A server whose queue is full gives EAGAIN at once.
    if (!socket.isValid() || !socketAddress(path, &address)
        || ::connect(socket.get(), reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
        *error = errnoMessage(errno);
        socket.reset();
        return false;
    }
    // Without it, the default holds.
    ::setsockopt(socket.get(), SOL_SOCKET, SO_SNDBUF, &ClientBufferBytes, sizeof ClientBufferBytes);
    if (detail::peerCredentials(socket.get()).otherUser) {
        *error = QStringLiteral("the server runs as another user");
        socket.reset();
        return false;
    }
    return true;
}

void IpcDescriptorClient::Private::warn(const QString& problem)
{
    if (!warned.contains(problem)) {
        warned.insert(problem);
        qWarning("PhosphorIpc::IpcDescriptorClient: %s", qPrintable(problem));
    }
}

IpcDescriptorClient::IpcDescriptorClient(const QString& socketPath, QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>(socketPath))
{
}

IpcDescriptorClient::~IpcDescriptorClient() = default;

QString IpcDescriptorClient::send(std::span<const int> descriptors)
{
    Q_ASSERT(thread() == QThread::currentThread());
    if (!d->path.startsWith(QLatin1Char('/'))) {
        d->warn(QStringLiteral("'%1' is not an absolute path").arg(d->path));
        return {};
    }
    if (descriptors.empty() || descriptors.size() > static_cast<size_t>(MaxDescriptorsPerMessage)) {
        d->warn(QStringLiteral("a message takes 1 to %1 descriptors, got %2")
                    .arg(MaxDescriptorsPerMessage)
                    .arg(descriptors.size()));
        return {};
    }
    QByteArray token = makeToken();
    iovec io{token.data(), static_cast<size_t>(token.size())};
    Control control;
    msghdr header{};
    header.msg_iov = &io;
    header.msg_iovlen = 1;
    header.msg_control = control.bytes.data();
    header.msg_controllen = CMSG_SPACE(descriptors.size_bytes());
    cmsghdr* const part = CMSG_FIRSTHDR(&header);
    part->cmsg_level = SOL_SOCKET;
    part->cmsg_type = SCM_RIGHTS;
    part->cmsg_len = CMSG_LEN(descriptors.size_bytes());
    std::memcpy(CMSG_DATA(part), descriptors.data(), descriptors.size_bytes());

    QString error;
    // The server of an old connection can be gone, and another one can run.
    for (bool isOld = d->socket.isValid();; isOld = false) {
        if (!isOld && !d->connectToServer(&error)) {
            break;
        }
        ssize_t sent = 0;
        do {
            sent = ::sendmsg(d->socket.get(), &header, MSG_DONTWAIT | MSG_NOSIGNAL);
        } while (sent < 0 && errno == EINTR);
        // The socket takes a message as a whole or not at all.
        if (sent >= 0) {
            d->warned.clear();
            return QString::fromLatin1(token);
        }
        const int code = errno;
        const bool isGone = code == EPIPE || code == ECONNRESET || code == ENOTCONN;
        if (isGone) {
            d->socket.reset();
        }
        if (!isGone || !isOld) {
            error = errnoMessage(code);
            break;
        }
    }
    d->warn(QStringLiteral("cannot send to '%1': %2").arg(d->path, error));
    return {};
}

} // namespace PhosphorIpc
