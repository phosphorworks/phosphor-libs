// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>
#include <QString>
#include <QtCore/qtclasshelpermacros.h>

#include <functional>
#include <optional>

namespace PhosphorIpcCli {

// Speaks the phosphor-ipc wire protocol over a QLocalSocket. Synchronous:
// connect one time, then send one request after another, each with a wait for
// its response. subscribe uses IpcClient, which has no waits.
//
// The program (Program::defaultSocket, or --socket) gives the socket path.
//
// Exit-code semantics live on the subcommand handlers; Client just
// reports success/failure + optional error message.
class Client : public QObject
{
    Q_OBJECT
public:
    explicit Client(QObject* parent = nullptr);
    Q_DISABLE_COPY_MOVE(Client)

    // Connect to socketPath. Returns false on failure (timeout,
    // refused). errorMessage populated. Aborts any prior open
    // socket first so retry-after-failure paths don't leak a
    // half-open connection.
    [[nodiscard]] bool connectTo(const QString& socketPath, int timeoutMs = 2000);

    // Sends a request, and waits for the response with the same `id`. A
    // response to an earlier request is dropped, and so is an event, unless
    // `onEvent` takes it. Returns the response, or std::nullopt on a timeout
    // or the end of the connection, with errorMessage. A timeoutMs of 0 waits
    // without a deadline (a deferred call answers when its work ends).
    [[nodiscard]] std::optional<QJsonObject> request(const QJsonObject& req, int timeoutMs = 2000,
                                                     const std::function<void(const QJsonObject&)>& onEvent = {});

    [[nodiscard]] QString errorMessage() const;

    // What made connectTo() or request() fail.
    enum class Failure {
        // There is no connection, so the request did not go out.
        NotConnected,
        // The connection ended after the request went out.
        ConnectionLost,
        TimedOut,
    };
    [[nodiscard]] Failure failure() const;

    // As this program last saw it. The server can be gone since then.
    [[nodiscard]] bool isConnected() const;

private:
    QLocalSocket m_socket;
    QByteArray m_readBuffer;
    QString m_errorMessage;
    Failure m_failure = Failure::NotConnected;
};

} // namespace PhosphorIpcCli
