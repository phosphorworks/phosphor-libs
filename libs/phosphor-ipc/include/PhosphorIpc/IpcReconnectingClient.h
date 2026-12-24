// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/phosphoripccore_export.h>

#include <QJsonArray>
#include <QObject>
#include <QString>
#include <QtCore/qtclasshelpermacros.h>
#include <QtTypes>

#include <memory>

namespace PhosphorIpc {

// A client that stays connected to a server that starts, stops and restarts,
// and that keeps its subscriptions over it.
//
//     PhosphorIpc::IpcReconnectingClient client(path);
//     client.subscribe(QStringLiteral("theme"), QStringLiteral("modeChanged"));
//     connect(&client, &PhosphorIpc::IpcReconnectingClient::ready, this, &Panel::readTheMode);
//     client.start();
//
// Connection
//   - The client connects when the socket appears at the path. It watches
//     the directory of the socket for that. A timer from 250 ms to 5 s is
//     the backup, for a directory that does not exist yet and for a socket
//     that refuses.
//   - ready() comes each time that all subscriptions are active after
//     something interrupted one: the connection, or the end of one
//     subscription by the server (a target that went away and came back).
//     It also comes after a new subscribe(). Events can be missing before
//     it, so read the state again there.
//   - A server that takes the connection and answers no subscribe for 5
//     seconds hangs. The client closes that connection, with
//     disconnected(), and tries again. A client without a subscription
//     asks nothing, so only its calls tell of such a server. The time of
//     an event loop that a callback or a slot runs does not count, and
//     neither does the time in which a long queue of requests moves.
//   - A subscription that the server refuses holds back ready(). The client
//     asks again, from 250 ms to 5 s apart, and warns one time.
//   - disconnected() comes one time after each ready(), when the connection
//     is lost. It also comes one time after start(), when the connection
//     fails before the first ready().
//
// Calls
//   - A call without a connection fails at once with NOT_CONNECTED, from
//     the event loop. The client never keeps it for later: an old write must
//     not run after a restart.
//
// The rules of IpcClient for callbacks, threads and destruction apply. So a
// slot of a signal, or a callback, never destroys the client. It uses
// deleteLater().
class PHOSPHORIPCCORE_EXPORT IpcReconnectingClient : public QObject
{
    Q_OBJECT
public:
    // `socketPath` is as for IpcClient::connectToServer().
    explicit IpcReconnectingClient(const QString& socketPath, QObject* parent = nullptr);
    ~IpcReconnectingClient() override;
    Q_DISABLE_COPY_MOVE(IpcReconnectingClient)

    // Starts to connect. Nothing happens when it runs already.
    void start();
    // Ends the connection and connects no more. The calls that wait fail
    // with CONNECTION_CLOSED. No signal comes after it until the next
    // start(). The subscriptions stay, for that start().
    void stop();

    // Subscribes to a signal of a target, now or with the next connection.
    // The handle stays the same over each reconnect, and is never 0. Two
    // subscriptions to one signal share one on the wire, and an event of it
    // comes one time.
    int subscribe(const QString& target, const QString& signalName);
    // No event of the signal comes after the last of its handles went.
    void unsubscribe(int handle);

    // As IpcClient::call(). The time limit is 5 seconds by default, and 0
    // is no limit. Returns 0 without a connection.
    qint64 call(const QString& target, const QString& fn, const QJsonArray& args, IpcClient::Callback callback,
                int timeoutMs = 5000);
    // As IpcClient::notify(). Without a connection the call is lost.
    void notify(const QString& target, const QString& fn, const QJsonArray& args);

    // As IpcClient::setMaxRequestLineBytes().
    void setMaxRequestLineBytes(qint64 bytes);

Q_SIGNALS:
    void ready();
    // `reason` is for people.
    void disconnected(const QString& reason);
    // An event of a subscription, or one that a target sent to this
    // connection (IpcRouter::sendEvent).
    void eventReceived(const QString& target, const QString& signalName, const QJsonArray& args);

private:
    struct Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorIpc
