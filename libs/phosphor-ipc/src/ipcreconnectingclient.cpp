// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpc/IpcReconnectingClient.h>

#include "ipcrouterdetail.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHash>
#include <QLatin1String>
#include <QList>
#include <QMetaObject>
#include <QStringList>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <ctime>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>

#include <sys/stat.h>
#include <sys/types.h>

namespace PhosphorIpc {

namespace {

constexpr int FirstDelayMs = 250;
constexpr int LastDelayMs = 5000;
// How many seconds the server can answer no subscribe. A call has the same
// limit.
constexpr int AnswerSeconds = 5;
// A write queue of this size can hold back a subscribe for long. A smaller one
// tells nothing: the socket still takes small calls to a server that hangs.
constexpr qint64 BacklogBytes = 64 * 1024;

// A timer whose delay doubles with each start, up to LastDelayMs.
class Backoff
{
public:
    explicit Backoff(QObject* parent)
        : timer(new QTimer(parent))
    {
        timer->setSingleShot(true);
    }
    void start()
    {
        if (!timer->isActive()) {
            timer->start(m_delayMs);
            m_delayMs = std::min(2 * m_delayMs, LastDelayMs);
        }
    }
    void reset()
    {
        timer->stop();
        m_delayMs = FirstDelayMs;
    }

    QTimer* const timer;

private:
    int m_delayMs = FirstDelayMs;
};

// Which file is at the path of the socket: a new server makes a new one.
// The time tells a new file that got the inode of the old one.
using FileId = std::tuple<dev_t, ino_t, time_t, long>;

std::optional<FileId> fileAt(const QString& path)
{
    struct stat info{};
    if (::lstat(QFile::encodeName(path).constData(), &info) != 0) {
        return std::nullopt;
    }
    return FileId(info.st_dev, info.st_ino, info.st_ctim.tv_sec, info.st_ctim.tv_nsec);
}

} // namespace

struct IpcReconnectingClient::Private
{
    // One subscription on the wire, for each handle with its signal.
    struct Wire
    {
        int handles = 0;
        // The request and the subscription, 0 while there is none.
        qint64 id = 0;
        bool active = false;
        // A subscribe that the server did not answer yet, and the seconds
        // that it waits.
        bool isAsking = false;
        int waitedSeconds = 0;
        // It did not fit in the write queue, and waits for the next try.
        bool isHeldBack = false;
        bool warned = false;
    };
    // Target and signal.
    using Key = std::pair<QString, QString>;

    Private(IpcReconnectingClient* client, const QString& socketPath)
        : q(client)
        , path(detail::socketFilePath(socketPath))
        , directory(QFileInfo(path).path())
        , connectBackoff(client)
        , subscribeBackoff(client)
        , answerTimer(new QTimer(client))
    {
        answerTimer->setInterval(1000);
    }

    [[nodiscard]] bool isConnected() const
    {
        return started && ipc->state() == IpcClient::State::Connected;
    }
    void connectNow();
    void onClosed(const QString& reason);
    void onDirectoryChanged();
    // Subscribes each signal that has no request.
    void subscribeAll();
    void subscribeOne(const Key& key, Wire& wire);
    void onSubscribed(const Key& key, qint64 id, const IpcReply& reply);
    void onSubscriptionEnded(qint64 id);
    // Counts a second for each subscribe that waits. After the last one the
    // server hangs: it took the connection and answers nothing.
    void onSecondWithoutAnswer();
    // Whether a subscribe waits for its answer.
    [[nodiscard]] bool isAsking() const;
    // Ends a subscription, and tries again when the request does not fit in
    // the write queue: the server would refuse the next one to the signal.
    void unsubscribeOnWire(qint64 id);
    // ready() when it is due.
    void checkReady();
    // The same from the event loop, for a function that the caller runs.
    void checkReadyLater();
    void forgetWires();

    IpcReconnectingClient* const q;
    const QString path;
    const QString directory;
    // A child of q, so that it moves to another thread with it. The
    // destructor of q ends the owner first. The pointer stays, for a callback
    // that uses q meanwhile.
    std::unique_ptr<IpcClient> ipcOwner = std::make_unique<IpcClient>(q);
    IpcClient* const ipc = ipcOwner.get();
    QFileSystemWatcher* watcher = nullptr;
    Backoff connectBackoff;
    Backoff subscribeBackoff;
    // Runs while a subscribe waits for its answer, from the last answer on.
    QTimer* const answerTimer;
    // The bytes in the write queue, and those that left it, at its last
    // timeout.
    qint64 queuedBefore = 0;
    qint64 writtenBefore = 0;
    // Why this client closed the connection itself.
    QString closeReason;
    bool started = false;
    // From connectToServer() to closed() of the same connection.
    bool attempting = false;
    // Connect again as soon as closed() of the running attempt came.
    bool again = false;
    // stop() ended the running attempt, so what still comes of it belongs to
    // nobody.
    bool stale = false;
    // Since connected().
    QElapsedTimer connection;
    // The socket file of the last attempt.
    std::optional<FileId> tried;
    // Something interrupted a subscription since the last ready().
    bool readyIsDue = true;
    // disconnected() came since the last ready().
    bool toldDisconnected = false;
    int lastHandle = 0;
    QHash<int, Key> handles;
    QHash<Key, Wire> wires;
    // Subscriptions on the wire that unsubscribeOnWire() has to end still.
    QList<qint64> leftovers;
};

IpcReconnectingClient::IpcReconnectingClient(const QString& socketPath, QObject* parent)
    : QObject(parent)
    , d(std::make_unique<Private>(this, socketPath))
{
    connect(d->ipc, &IpcClient::connected, this, [this] {
        d->connection.start();
        d->subscribeAll();
        d->checkReady();
    });
    connect(d->ipc, &IpcClient::closed, this, [this](const QString& reason) {
        d->onClosed(reason);
    });
    connect(d->ipc, &IpcClient::subscriptionEnded, this, [this](qint64 id) {
        d->onSubscriptionEnded(id);
    });
    connect(d->ipc, &IpcClient::eventReceived, this,
            [this](qint64, const QString& target, const QString& signalName, const QJsonArray& args) {
                if (d->started && !d->stale) {
                    Q_EMIT eventReceived(target, signalName, args);
                }
            });
    connect(d->connectBackoff.timer, &QTimer::timeout, this, [this] {
        d->connectNow();
    });
    connect(d->subscribeBackoff.timer, &QTimer::timeout, this, [this] {
        d->subscribeAll();
    });
    connect(d->answerTimer, &QTimer::timeout, this, [this] {
        d->onSecondWithoutAnswer();
    });
}

IpcReconnectingClient::~IpcReconnectingClient()
{
    // Before `d`, and not after it in ~QObject: the callbacks of the calls
    // go with the client, and what they hold can use this object. No signal
    // of the client reaches it any more.
    d->started = false;
    d->forgetWires();
    d->ipc->disconnect(this);
    d->ipcOwner.reset();
}

void IpcReconnectingClient::start()
{
    if (d->started) {
        return;
    }
    d->started = true;
    d->readyIsDue = true;
    d->toldDisconnected = false;
    d->connectNow();
}

void IpcReconnectingClient::stop()
{
    d->started = false;
    d->again = false;
    d->stale = d->attempting;
    d->connectBackoff.reset();
    d->subscribeBackoff.reset();
    if (d->watcher) {
        d->watcher->disconnect(this);
        std::exchange(d->watcher, nullptr)->deleteLater();
    }
    d->ipc->close();
    d->forgetWires();
}

int IpcReconnectingClient::subscribe(const QString& target, const QString& signalName)
{
    const Private::Key key(target, signalName);
    const int handle = ++d->lastHandle;
    d->handles.insert(handle, key);
    Private::Wire& wire = d->wires[key];
    ++wire.handles;
    d->readyIsDue = true;
    if (wire.active) {
        d->checkReadyLater();
    } else if (wire.id == 0 && d->isConnected()) {
        d->subscribeOne(key, wire);
    }
    return handle;
}

void IpcReconnectingClient::unsubscribe(int handle)
{
    const auto found = d->handles.constFind(handle);
    if (found == d->handles.cend()) {
        return;
    }
    const auto wire = d->wires.find(found.value());
    d->handles.erase(found);
    if (--wire->handles > 0) {
        return;
    }
    const qint64 id = wire->id;
    d->wires.erase(wire);
    if (!d->isAsking()) {
        d->answerTimer->stop();
    }
    if (id != 0) {
        d->unsubscribeOnWire(id);
    }
    // It can be the one that ready() waited for.
    d->checkReadyLater();
}

qint64 IpcReconnectingClient::call(const QString& target, const QString& fn, const QJsonArray& args,
                                   IpcClient::Callback callback, int timeoutMs)
{
    // The destructor runs, and a callback that it dropped held an object that
    // calls.
    if (!d->ipcOwner) {
        return 0;
    }
    // IpcClient refuses a call from another thread, whose state this
    // function must not read.
    if (QThread::currentThread() != thread() || d->ipc->state() == IpcClient::State::Connected) {
        return d->ipc->call(target, fn, args, std::move(callback), timeoutMs);
    }
    // IpcClient keeps a request while it connects, and this client does not.
    if (callback) {
        IpcReply reply;
        reply.errorCode = QString::fromLatin1(ClientErrorCode::NotConnected);
        reply.errorMessage = QStringLiteral("the client is not connected to a server");
        reply.fromClient = true;
        QMetaObject::invokeMethod(
            d->ipc,
            [callback = std::move(callback), reply = std::move(reply)] {
                callback(reply);
            },
            Qt::QueuedConnection);
    }
    return 0;
}

void IpcReconnectingClient::notify(const QString& target, const QString& fn, const QJsonArray& args)
{
    if (d->ipcOwner && (QThread::currentThread() != thread() || d->ipc->state() == IpcClient::State::Connected)) {
        d->ipc->notify(target, fn, args);
    }
}

void IpcReconnectingClient::setMaxRequestLineBytes(qint64 bytes)
{
    d->ipc->setMaxRequestLineBytes(bytes);
}

void IpcReconnectingClient::Private::connectNow()
{
    if (!started) {
        return;
    }
    if (attempting) {
        // stop() and start() in one turn of the event loop, or a new socket
        // before the failure of the last attempt arrived.
        again = true;
        return;
    }
    connectBackoff.timer->stop();
    if (!watcher) {
        watcher = new QFileSystemWatcher(q);
        connect(watcher, &QFileSystemWatcher::directoryChanged, q, [this] {
            onDirectoryChanged();
        });
    }
    // Each time: Qt drops a directory that went away. Before the attempt,
    // so that a socket that appears after it is seen.
    if (watcher->directories().isEmpty() && QFileInfo::exists(directory)) {
        watcher->addPath(directory);
    }
    tried = fileAt(path);
    attempting = ipc->connectToServer(path);
}

void IpcReconnectingClient::Private::onDirectoryChanged()
{
    // Other programs change the runtime directory too, so only a new file at
    // the path counts.
    if (started && ipc->state() == IpcClient::State::Unconnected) {
        const std::optional<FileId> file = fileAt(path);
        if (file && file != tried) {
            connectNow();
        }
    }
}

void IpcReconnectingClient::Private::onClosed(const QString& reason)
{
    attempting = false;
    const bool wasStale = std::exchange(stale, false);
    const QString ownReason = std::exchange(closeReason, {});
    // One that this client ended itself did not show that the server works.
    const bool lasted = ownReason.isEmpty() && connection.isValid() && connection.hasExpired(LastDelayMs);
    connection.invalidate();
    if (!started) {
        return;
    }
    if (wasStale) {
        // stop() told the caller, and start() waits for this.
        again = false;
        connectNow();
        return;
    }
    forgetWires();
    if (lasted) {
        connectBackoff.reset();
    }
    subscribeBackoff.reset();
    readyIsDue = true;
    // The new socket can come before this: onDirectoryChanged() then had a
    // connection still, and did nothing.
    const std::optional<FileId> file = fileAt(path);
    if (std::exchange(again, false) || (file && file != tried)) {
        connectNow();
    } else {
        connectBackoff.start();
    }
    if (!std::exchange(toldDisconnected, true)) {
        Q_EMIT q->disconnected(ownReason.isEmpty() ? reason : ownReason);
    }
}

void IpcReconnectingClient::Private::forgetWires()
{
    for (Wire& wire : wires) {
        wire.id = 0;
        wire.active = false;
        wire.isAsking = false;
        wire.isHeldBack = false;
    }
    leftovers.clear();
    answerTimer->stop();
}

void IpcReconnectingClient::Private::onSecondWithoutAnswer()
{
    // While a callback or a slot runs an event loop, the answer can wait
    // behind it. A thread that is blocked gets one timeout for the whole time,
    // so that time counts as one second.
    if (!isConnected() || ipc->isHandlingLine()) {
        return;
    }
    // A subscribe can wait behind other requests, or not fit in the write
    // queue. That is no hang while the server still reads.
    const qint64 queued = ipc->queuedBytes();
    const qint64 written = ipc->writtenBytes();
    const bool hasBacklog = std::max(std::exchange(queuedBefore, queued), queued) >= BacklogBytes;
    const bool isReading = written > std::exchange(writtenBefore, written);
    int longest = 0;
    for (Wire& wire : wires) {
        if ((hasBacklog && isReading) || (wire.isHeldBack && queued == 0)) {
            wire.waitedSeconds = 0;
        } else if (wire.isAsking) {
            longest = std::max(longest, ++wire.waitedSeconds);
        }
    }
    if (longest >= AnswerSeconds) {
        closeReason = QStringLiteral("the server did not answer a subscribe within %1 seconds").arg(AnswerSeconds);
        // closed() comes from the event loop, and tries again.
        ipc->close();
    }
}

bool IpcReconnectingClient::Private::isAsking() const
{
    return std::any_of(wires.cbegin(), wires.cend(), [](const Wire& wire) {
        return wire.isAsking;
    });
}

void IpcReconnectingClient::Private::unsubscribeOnWire(qint64 id)
{
    ipc->unsubscribe(id, [this, id](const IpcReply& reply) {
        if (reply.fromClient && reply.errorCode == QLatin1String(ClientErrorCode::WriteQueueFull) && isConnected()) {
            leftovers.append(id);
            subscribeBackoff.start();
        }
    });
}

void IpcReconnectingClient::Private::subscribeAll()
{
    if (!isConnected()) {
        return;
    }
    for (const qint64 id : std::exchange(leftovers, {})) {
        unsubscribeOnWire(id);
    }
    for (auto it = wires.begin(); it != wires.end(); ++it) {
        if (it->id == 0) {
            subscribeOne(it.key(), *it);
        }
    }
}

void IpcReconnectingClient::Private::subscribeOne(const Key& key, Wire& wire)
{
    // The callback runs from the event loop, so the id is set by then.
    const auto id = std::make_shared<qint64>(0);
    *id = ipc->subscribe(key.first, key.second, [this, key, id](const IpcReply& reply) {
        onSubscribed(key, *id, reply);
    });
    wire.id = *id;
    wire.isHeldBack = false;
    if (!std::exchange(wire.isAsking, true)) {
        // The first second of a timer that runs already is not a whole one.
        wire.waitedSeconds = answerTimer->isActive() ? -1 : 0;
    }
    if (!answerTimer->isActive()) {
        queuedBefore = 0;
        writtenBefore = ipc->writtenBytes();
        answerTimer->start();
    }
}

void IpcReconnectingClient::Private::onSubscribed(const Key& key, qint64 id, const IpcReply& reply)
{
    const auto wire = wires.find(key);
    // unsubscribe() ended it, or its connection ended.
    if (wire == wires.end() || wire->id != id) {
        return;
    }
    wire->isHeldBack = reply.fromClient && reply.errorCode == QLatin1String(ClientErrorCode::WriteQueueFull);
    wire->isAsking = wire->isHeldBack;
    if (!isAsking()) {
        answerTimer->stop();
    }
    // Each answer shows that the server works. An error of the client tells
    // nothing about it.
    if (!reply.fromClient || reply.errorCode == QLatin1String(ClientErrorCode::MalformedReply)) {
        for (Wire& other : wires) {
            other.waitedSeconds = 0;
        }
    }
    if (!reply.isError()) {
        wire->active = true;
        wire->warned = false;
        checkReady();
        return;
    }
    wire->id = 0;
    // The end of the connection asks for all of them again.
    if (!isConnected()) {
        return;
    }
    if (!std::exchange(wire->warned, true)) {
        qWarning("PhosphorIpc::IpcReconnectingClient: cannot subscribe to '%s.%s', and tries again: %s: %s",
                 qPrintable(key.first), qPrintable(key.second), qPrintable(reply.errorCode),
                 qPrintable(reply.errorMessage));
    }
    subscribeBackoff.start();
}

void IpcReconnectingClient::Private::onSubscriptionEnded(qint64 id)
{
    const auto it = std::find_if(wires.begin(), wires.end(), [id](const Wire& wire) {
        return wire.id == id;
    });
    if (it == wires.end()) {
        return;
    }
    it->id = 0;
    it->active = false;
    readyIsDue = true;
    // At once: after a reload the target is there again already.
    if (isConnected()) {
        subscribeOne(it.key(), *it);
    }
}

void IpcReconnectingClient::Private::checkReadyLater()
{
    QMetaObject::invokeMethod(
        q,
        [this] {
            checkReady();
        },
        Qt::QueuedConnection);
}

void IpcReconnectingClient::Private::checkReady()
{
    const bool allActive = std::all_of(wires.cbegin(), wires.cend(), [](const Wire& wire) {
        return wire.active;
    });
    if (!readyIsDue || !isConnected() || !allActive) {
        return;
    }
    readyIsDue = false;
    toldDisconnected = false;
    // An accepted subscription shows that the server works. Without one, only
    // a connection that lasts does (onClosed): a server that is full accepts
    // a connection and closes it.
    if (!wires.isEmpty()) {
        connectBackoff.reset();
    }
    if (leftovers.isEmpty()) {
        subscribeBackoff.reset();
    }
    Q_EMIT q->ready();
}

} // namespace PhosphorIpc
