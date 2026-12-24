// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpc/SingleInstanceSocket.h>

#include <PhosphorIpc/IpcCallContext.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcRouter.h>

#include "ipcrouterdetail.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1String>
#include <QLocalSocket>
#include <QMetaObject>
#include <QThread>

#include <algorithm>
#include <cerrno>
#include <functional>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace PhosphorIpc {

namespace {

constexpr int ActivateTimeoutMs = 2000;
// Between two tries for the lock or the connection.
constexpr int RetryMs = 20;

QString targetName()
{
    return QStringLiteral("instance");
}

// The target of the router in the instance.
class Instance : public QObject, protected IpcCallContext
{
    Q_OBJECT
public:
    // Gets the connection of the call and its arguments.
    using Handler = std::function<void(quint64, const QStringList&, const QString&)>;

    explicit Instance(Handler handler)
        : m_handler(std::move(handler))
    {
    }

    Q_INVOKABLE void activate(const QStringList& arguments, const QString& activationToken)
    {
        m_handler(connectionId(), arguments, activationToken);
    }

private:
    const Handler m_handler;
};

// A descriptor that holds the lock on the file, or -1. `*isBusy` tells
// whether another process holds it. Else a warning tells what failed.
int lockFile(const QString& path, bool* isBusy)
{
    *isBusy = false;
    const int descriptor = ::open(QFile::encodeName(path).constData(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    int error = errno;
    if (descriptor >= 0) {
        int locked = 0;
        do {
            locked = ::flock(descriptor, LOCK_EX | LOCK_NB);
        } while (locked != 0 && errno == EINTR);
        if (locked == 0) {
            return descriptor;
        }
        error = errno;
        ::close(descriptor);
        *isBusy = error == EWOULDBLOCK;
    }
    if (!*isBusy) {
        qWarning("PhosphorIpc::SingleInstanceSocket: cannot lock '%s': %s", qPrintable(path),
                 std::generic_category().message(error).c_str());
    }
    return -1;
}

} // namespace

struct SingleInstanceSocket::Private
{
    Private(SingleInstanceSocket* socket, const QString& socketPath)
        : q(socket)
        , path(socketPath)
        , target([this](quint64 connection, const QStringList& arguments, const QString& token) {
            tellLater(connection, arguments, token);
        })
    {
    }

    // An absolute path. A relative one, or none, is a file in the working
    // directory, which other programs share.
    [[nodiscard]] bool hasPath() const
    {
        if (path.startsWith(QLatin1Char('/'))) {
            return true;
        }
        qWarning("PhosphorIpc::SingleInstanceSocket: '%s' is not an absolute path", qPrintable(path));
        return false;
    }

    void tellLater(quint64 connection, const QStringList& arguments, const QString& token)
    {
        // Runs when the router wrote the reply. The other process waits for
        // it, and a slot can take its time, so the reply goes out first.
        QMetaObject::invokeMethod(
            q,
            [this, connection, arguments, token] {
                router.flushConnection(connection);
                Q_EMIT q->activated(arguments, token);
            },
            Qt::QueuedConnection);
    }

    SingleInstanceSocket* const q;
    const QString path;
    // Holds the lock. Nothing closes it in the instance, so that the kernel
    // does it at the exit.
    int lock = -1;
    // The router comes after its target, so that it goes first.
    Instance target;
    IpcRouter router;
};

SingleInstanceSocket::SingleInstanceSocket(const QString& socketPath, QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>(this, socketPath))
{
}

SingleInstanceSocket::~SingleInstanceSocket() = default;

SingleInstanceSocket::Result SingleInstanceSocket::acquire(int waitMs)
{
    if (d->lock >= 0) {
        return Result::Primary;
    }
    if (!d->hasPath()) {
        return Result::Error;
    }
    if (!QCoreApplication::instance()) {
        qWarning("PhosphorIpc::SingleInstanceSocket: acquire() needs a QCoreApplication, or no later start is heard");
        return Result::Error;
    }
    const QDeadlineTimer deadline(std::max(0, waitMs));
    for (;;) {
        bool isBusy = false;
        d->lock = lockFile(d->path + QStringLiteral(".lock"), &isBusy);
        if (d->lock >= 0) {
            break;
        }
        if (!isBusy) {
            return Result::Error;
        }
        if (deadline.hasExpired()) {
            return Result::Secondary;
        }
        QThread::msleep(static_cast<unsigned long>(std::min<qint64>(RetryMs, deadline.remainingTime() + 1)));
    }
    // A socket that is there is one that a crash left: the lock keeps every
    // other starter away from it.
    if (!d->router.registerTarget(targetName(), &d->target) || !d->router.start(d->path)) {
        // This process is no instance, so a later start can be.
        ::close(std::exchange(d->lock, -1));
        return Result::Error;
    }
    return Result::Primary;
}

bool SingleInstanceSocket::activate(const QStringList& arguments, const QString& activationToken)
{
    if (!d->hasPath()) {
        return false;
    }
    const QDeadlineTimer deadline(ActivateTimeoutMs);
    QLocalSocket socket;
    for (;;) {
        // It connects at once, fails, or waits for a full queue
        // (detail::FullQueueRetryMs).
        socket.connectToServer(d->path);
        if (socket.state() == QLocalSocket::ConnectedState) {
            break;
        }
        socket.abort();
        if (deadline.hasExpired()) {
            return false;
        }
        QThread::msleep(RetryMs);
    }
    if (detail::peerCredentials(socket).otherUser) {
        qWarning("PhosphorIpc::SingleInstanceSocket: the server at '%s' runs as another user", qPrintable(d->path));
        return false;
    }
    const QJsonObject call{
        {QLatin1String(Field::Type), QLatin1String(RequestType::Call)},
        {QLatin1String(Field::Id), 1},
        {QLatin1String(Field::Target), targetName()},
        {QLatin1String(Field::Fn), QStringLiteral("activate")},
        {QLatin1String(Field::Args), QJsonArray{QJsonArray::fromStringList(arguments), activationToken}}};
    socket.write(writeLine(call));
    while (!socket.canReadLine()) {
        if (!socket.waitForReadyRead(static_cast<int>(deadline.remainingTime()))) {
            return false;
        }
    }
    const QJsonObject answer = QJsonDocument::fromJson(socket.readLine()).object();
    return answer.value(QLatin1String(Field::Type)) == QLatin1String(ResponseType::Reply);
}

} // namespace PhosphorIpc

#include "singleinstancesocket.moc"
