// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// Subscribe / unsubscribe / broadcast / targeted-event paths for
// IpcRouter, and the subscriber counts behind hasSubscribers. The methods
// are members of IpcRouter and reach into its per-connection state (the
// subscriptions, the connection ids); the split from ipcrouter.cpp is
// purely organisational. Meta-helpers and the per-connection caps live in
// ipcrouterdetail.h: dispatch() and handleSubscribe() share the
// introspection floor, and broadcastEvent() and sendEvent() the output
// limit.

#include <PhosphorIpc/IpcRouter.h>

#include "ipcrouterdetail.h"

#include <PhosphorIpc/IpcProtocol.h>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QLocalSocket>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QThread>
#include <QVarLengthArray>

#include <charconv>
#include <optional>

namespace PhosphorIpc {

void IpcRouter::handleSubscribe(QLocalSocket* socket, const Request& req)
{
    if (const std::optional<CallError> error = subscriptionError(socket, req.id, req.target, req.signalName)) {
        socket->write(writeLine(buildError(req.id, error->code, error->message, error->detail)));
        return;
    }
    // Subscription id == request id; clients use that on subsequent
    // unsubscribe and to demultiplex inbound events. The router
    // doesn't enforce uniqueness across all clients, id is scoped
    // per-socket because the wire identity is (socket, subscriptionId).
    const CallRequest request{.id = req.id, .signalName = req.signalName, .object = target(req.target)};
    if (req.fn.isEmpty()) {
        // Acknowledge the subscription is live so the client knows to
        // start streaming events.
        sendResult(socket, req.target, request, QJsonValue::Null);
        return;
    }
    // The subscription starts with the answer of the query, not before it.
    // A change that the query itself makes is in its result, and an event
    // ahead of the reply would reach a client that does not know the
    // subscription yet.
    runCall(socket, req, request);
}

std::optional<IpcRouter::CallError> IpcRouter::subscriptionError(QLocalSocket* socket, qint64 id,
                                                                 const QString& targetName, const QString& signalName)
{
    const auto error = [](const char* code, const QString& message) {
        return CallError{QString::fromUtf8(code), message, {}};
    };
    const auto targetIt = m_targets.find(targetName);
    QObject* obj = (targetIt != m_targets.end()) ? targetIt.value().object.data() : nullptr;
    if (!obj) {
        return error(ErrorCode::NoSuchTarget, QStringLiteral("unknown target '%1'").arg(targetName));
    }
    // Validate the signal name against the target's cached signal table.
    ensureTargetCache(targetIt.value(), obj);
    if (!hasCachedSignal(targetIt.value(), signalName)) {
        return error(ErrorCode::NoSuchSignal,
                     QStringLiteral("target '%1' has no signal '%2'").arg(targetName, signalName));
    }
    // Per-socket cap on subscriptions. A misbehaving client can't
    // pin amplification factor on broadcastEvent by stacking
    // thousands of subscriptions; reject past the cap with a
    // MALFORMED_REQUEST (the closest existing code that fits "your
    // request was structurally fine but exceeded a server-side
    // resource limit"; adding a dedicated code would be a wire
    // break in this protocol version).
    const QList<Subscription> subs = m_subscriptionsBySocket.value(socket);
    if (subs.size() >= detail::MaxSubscriptionsPerSocket) {
        return error(
            ErrorCode::MalformedRequest,
            QStringLiteral("subscription cap of %1 per socket exceeded").arg(detail::MaxSubscriptionsPerSocket));
    }
    // Reject duplicate (target, signal) subscriptions on the same
    // socket. Each subscribe call gets a distinct subscriptionId
    // (the request id), so without this guard a client that calls
    // subscribe N times for the same signal receives N copies of
    // every event and inflates the write-side cost N-fold.
    // Reject a subscriptionId already in use on the socket too: two
    // streams under one id could not be told apart, and unsubscribe would
    // end only one of them.
    for (const Subscription& existing : subs) {
        if (existing.target == targetName && existing.signalName == signalName) {
            return error(ErrorCode::MalformedRequest,
                         QStringLiteral("already subscribed to '%1.%2' on this connection (subscriptionId %3)")
                             .arg(targetName, signalName)
                             .arg(existing.subscriptionId));
        }
        if (existing.subscriptionId == id) {
            return error(ErrorCode::MalformedRequest,
                         QStringLiteral("subscriptionId %1 is already in use on this connection (by '%2.%3')")
                             .arg(id)
                             .arg(existing.target, existing.signalName));
        }
    }
    return std::nullopt;
}

void IpcRouter::addSubscription(QLocalSocket* socket, qint64 id, const QString& targetName, const QString& signalName)
{
    const Subscription subscription{id, targetName, signalName};
    m_subscriptionsBySocket[socket].append(subscription);
    countSubscription(subscription);
}

bool IpcRouter::cancelPendingQuery(QLocalSocket* socket, qint64 subscriptionId)
{
    const QSet<quint64> tokens = m_pendingTokensByConnection.value(m_connectionBySocket.value(socket).id);
    for (const quint64 token : tokens) {
        const auto pending = m_pendingCalls.constFind(token);
        if (pending == m_pendingCalls.cend() || pending->request.signalName.isEmpty()
            || pending->request.id != subscriptionId) {
            continue;
        }
        takePendingCall(token);
        socket->write(writeLine(buildError(subscriptionId, QString::fromUtf8(ErrorCode::Canceled),
                                           QStringLiteral("the client ended the subscription before its query "
                                                          "answered"))));
        return true;
    }
    return false;
}

void IpcRouter::handleUnsubscribe(QLocalSocket* socket, qint64 id, qint64 subscriptionId)
{
    // The query of the subscribe can wait for its answer still. Without this
    // the answer would start a subscription that the client ended.
    if (cancelPendingQuery(socket, subscriptionId)) {
        socket->write(writeLine(buildReply(id, QJsonValue::Null)));
        return;
    }
    auto it = m_subscriptionsBySocket.find(socket);
    if (it == m_subscriptionsBySocket.end()) {
        socket->write(writeLine(buildError(id, QString::fromUtf8(ErrorCode::NoSuchSubscription),
                                           QStringLiteral("no subscriptions on this connection"))));
        return;
    }
    QList<Subscription>& subs = it.value();
    for (qsizetype i = 0; i < subs.size(); ++i) {
        if (subs.at(i).subscriptionId == subscriptionId) {
            uncountSubscription(subs.at(i));
            const qsizetype last = subs.size() - 1;
            if (i != last) {
                subs[i] = std::move(subs[last]);
            }
            subs.pop_back();
            socket->write(writeLine(buildReply(id, QJsonValue::Null)));
            return;
        }
    }
    socket->write(writeLine(buildError(id, QString::fromUtf8(ErrorCode::NoSuchSubscription),
                                       QStringLiteral("unknown subscriptionId %1").arg(subscriptionId))));
}

bool IpcRouter::hasSubscribers(const QString& targetName, const QString& signalName) const
{
    return m_subscriberCounts.contains(SubscriberKey(targetName, signalName));
}

void IpcRouter::countSubscription(const Subscription& subscription)
{
    const SubscriberKey key(subscription.target, subscription.signalName);
    int& count = m_subscriberCounts[key];
    if (++count == 1) {
        bookSubscribersChange(key);
    }
}

void IpcRouter::uncountSubscription(const Subscription& subscription)
{
    const SubscriberKey key(subscription.target, subscription.signalName);
    const auto it = m_subscriberCounts.find(key);
    Q_ASSERT(it != m_subscriberCounts.end());
    if (it == m_subscriberCounts.end()) {
        return;
    }
    if (--it.value() == 0) {
        m_subscriberCounts.erase(it);
        bookSubscribersChange(key);
    }
}

void IpcRouter::uncountAllSubscriptions()
{
    for (auto it = m_subscriberCounts.cbegin(); it != m_subscriberCounts.cend(); ++it) {
        bookSubscribersChange(it.key());
    }
    m_subscriberCounts.clear();
}

void IpcRouter::bookSubscribersChange(const SubscriberKey& key)
{
    // One queued announcement serves every change booked before it runs,
    // as connectionGone does for closes. A pair that changes back before
    // then stays booked, and announceSubscribers finds nothing to tell.
    const bool firstBooked = m_subscribersToAnnounce.isEmpty();
    m_subscribersToAnnounce.insert(key);
    if (firstBooked) {
        QMetaObject::invokeMethod(this, &IpcRouter::announceSubscribers, Qt::QueuedConnection);
    }
}

void IpcRouter::announceSubscribers()
{
    // One pair at a time, not a range loop: a slot may change the
    // subscriptions (unregisterTarget, stop()), which books more pairs
    // while these are being sent. A slot that destroys the router ends
    // the loop, as in announceClosedConnections.
    const QPointer<IpcRouter> self(this);
    while (self && !m_subscribersToAnnounce.isEmpty()) {
        const auto first = m_subscribersToAnnounce.begin();
        const SubscriberKey key = *first;
        m_subscribersToAnnounce.erase(first);
        const bool subscribed = m_subscriberCounts.contains(key);
        if (subscribed == m_announcedSubscribed.contains(key)) {
            continue;
        }
        if (subscribed) {
            m_announcedSubscribed.insert(key);
        } else {
            m_announcedSubscribed.remove(key);
        }
        Q_EMIT subscribersChanged(key.first, key.second);
    }
}

void IpcRouter::broadcastEvent(const QString& targetName, const QString& signalName, const QJsonArray& args)
{
    // As in sendEvent: a target that finishes work on another thread must
    // not race the router's sockets and subscription lists.
    const bool onRouterThread = thread() == QThread::currentThread();
    Q_ASSERT(onRouterThread);
    if (!onRouterThread) {
        qWarning("PhosphorIpc::IpcRouter::broadcastEvent: called off the router's thread; the event is dropped");
        return;
    }
    if (!hasSubscribers(targetName, signalName)) {
        return;
    }
    // Snapshot the matching (socket, subscriptionId) pairs BEFORE
    // any write/flush. QLocalSocket::write or flush can synchronously
    // emit errorOccurred / disconnected (peer closed the socket
    // between accept and send, for instance); the disconnected signal
    // re-enters handleClientDisconnected which removes the matching
    // entry from m_subscriptionsBySocket. Iterating the hash while
    // that mutation runs would invalidate our iterator and either
    // crash or skip live subscribers. Materializing the dispatch
    // list first lets the send loop tolerate concurrent prunes.
    //
    // Iteration is O(N subscriptions); for the expected per-process
    // subscription count (≤ ~50 in any realistic shell deployment)
    // the linear scan is cheaper than an index of subscribers. The
    // counts behind hasSubscribers end a broadcast with none above.
    struct PendingSend
    {
        QPointer<QLocalSocket> socket;
        qint64 subscriptionId;
    };
    // Stack buffer holds up to 16 subscribers without heap allocation and
    // spills to heap storage past 16 subscribers.
    QVarLengthArray<PendingSend, 16> pending;
    for (auto it = m_subscriptionsBySocket.cbegin(); it != m_subscriptionsBySocket.cend(); ++it) {
        QLocalSocket* sock = it.key();
        if (!sock || sock->state() != QLocalSocket::ConnectedState) {
            continue;
        }
        for (const Subscription& sub : it.value()) {
            if (sub.target == targetName && sub.signalName == signalName) {
                pending.append({QPointer<QLocalSocket>(sock), sub.subscriptionId});
            }
        }
    }
    if (pending.isEmpty()) {
        return;
    }

    // Serialize the shared event args array and constant NDJSON prefix once
    // for all subscribers. Append each subscriber's id and suffix into the
    // same pre-reserved buffer.
    const QByteArray argsJson = QJsonDocument(args).toJson(QJsonDocument::Compact);
    QByteArray line;
    line.reserve(argsJson.size() + 64);
    line.append(R"({"args":)");
    line.append(argsJson);
    line.append(R"(,"subscriptionId":)");
    const qsizetype prefixLen = line.size();

    char idBuf[24];
    for (const PendingSend& p : pending) {
        QLocalSocket* sock = p.socket.data();
        if (!sock || sock->state() != QLocalSocket::ConnectedState) {
            continue;
        }
        if (sock->bytesToWrite() > detail::MaxBytesToWrite) {
            qWarning(
                "PhosphorIpc::IpcRouter::broadcastEvent: subscriber on '%s/%s' is %lld bytes behind; "
                "closing the connection",
                qPrintable(targetName), qPrintable(signalName), static_cast<long long>(sock->bytesToWrite()));
            sock->abort();
            continue;
        }
        line.truncate(prefixLen);
        const auto [ptr, ec] = std::to_chars(idBuf, idBuf + sizeof(idBuf), p.subscriptionId);
        Q_ASSERT(ec == std::errc{});
        line.append(idBuf, static_cast<qsizetype>(ptr - idBuf));
        line.append(R"(,"type":"event"})");
        line.append('\n');
        sock->write(line);
    }
}

bool IpcRouter::sendEvent(quint64 connectionId, const QString& targetName, const QString& signalName,
                          const QJsonArray& args)
{
    return sendEvent(connectionId, targetName, signalName, args, nullptr);
}

bool IpcRouter::sendEvent(quint64 connectionId, const QString& targetName, const QString& signalName,
                          const QJsonArray& args, qint64* lineBytes)
{
    if (lineBytes) {
        *lineBytes = 0;
    }
    // Targets that defer their replies finish work on other threads; an
    // event sent from one would race the router's sockets and maps.
    const bool onRouterThread = thread() == QThread::currentThread();
    Q_ASSERT(onRouterThread);
    if (!onRouterThread) {
        qWarning("PhosphorIpc::IpcRouter::sendEvent: called off the router's thread; the event is dropped");
        return false;
    }
    if (targetName.isEmpty() || signalName.isEmpty()) {
        return false;
    }
    QLocalSocket* sock = connectedSocket(connectionId);
    if (!sock) {
        return false;
    }
    // The broadcast cap and its close, for the same reason: a client that
    // stopped reading must not grow the write queue without bound. The
    // abort runs handleClientDisconnected at once, which books the
    // connection for connectionClosed; that signal comes from the event
    // loop, not from inside this call.
    if (sock->bytesToWrite() > detail::MaxBytesToWrite) {
        qWarning("PhosphorIpc::IpcRouter::sendEvent: connection %llu is %lld bytes behind; closing the connection",
                 static_cast<unsigned long long>(connectionId), static_cast<long long>(sock->bytesToWrite()));
        sock->abort();
        return false;
    }
    // No flush(), as in broadcastEvent: the write goes out from the event
    // loop, in order with everything else written to the socket.
    const QByteArray line = writeLine(buildEvent(targetName, signalName, args));
    sock->write(line);
    if (lineBytes) {
        *lineBytes = line.size();
    }
    return true;
}

} // namespace PhosphorIpc
