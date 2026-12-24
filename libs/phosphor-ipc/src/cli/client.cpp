// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "client.h"

#include <PhosphorIpc/IpcProtocol.h>

#include "../ipcrouterdetail.h"

#include <QByteArray>
#include <QDeadlineTimer>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonValue>
#include <QLatin1String>
#include <QThread>
#include <QTimer>

namespace PhosphorIpcCli {

Client::Client(QObject* parent)
    : QObject(parent)
{
}

bool Client::connectTo(const QString& socketPath, int timeoutMs)
{
    m_failure = Failure::NotConnected;
    if (socketPath.isEmpty()) {
        m_errorMessage = QStringLiteral("no socket path (give --socket PATH)");
        return false;
    }
    // Reset any prior connection so retry-after-failure callers
    // don't leak a half-open socket. abort() is QLocalSocket's
    // documented hard-reset.
    if (m_socket.state() != QLocalSocket::UnconnectedState) {
        m_socket.abort();
    }
    const QDeadlineTimer deadline(timeoutMs);
    for (;;) {
        // It connects at once, fails, or waits for a full queue
        // (detail::FullQueueRetryMs).
        m_socket.connectToServer(socketPath);
        if (m_socket.state() != QLocalSocket::ConnectingState) {
            break;
        }
        m_socket.abort();
        if (deadline.hasExpired()) {
            m_errorMessage = QStringLiteral("connect to '%1' failed: the server accepts no connection").arg(socketPath);
            return false;
        }
        QThread::msleep(PhosphorIpc::detail::FullQueueRetryMs);
    }
    if (m_socket.state() != QLocalSocket::ConnectedState) {
        m_errorMessage = QStringLiteral("connect to '%1' failed: %2").arg(socketPath, m_socket.errorString());
        return false;
    }
    if (PhosphorIpc::detail::peerCredentials(m_socket).otherUser) {
        m_socket.abort();
        m_errorMessage = QStringLiteral("connect to '%1' failed: the server runs as another user").arg(socketPath);
        return false;
    }
    return true;
}

std::optional<QJsonObject> Client::request(const QJsonObject& req, int timeoutMs,
                                           const std::function<void(const QJsonObject&)>& onEvent)
{
    if (m_socket.state() != QLocalSocket::ConnectedState) {
        m_failure = Failure::NotConnected;
        m_errorMessage = QStringLiteral("not connected");
        return std::nullopt;
    }

    // What an earlier request left does not answer this one.
    m_readBuffer.clear();

    const qint64 expectedId = req.value(QLatin1String(PhosphorIpc::Field::Id)).toInteger();

    // QLocalSocket::waitForReadyRead on Linux doesn't reliably pump
    // the peer's accept / write loop. Use an explicit QEventLoop
    // with a QTimer deadline (same pattern as the e2e tests).
    std::optional<QJsonObject> matched;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);

    auto drain = [&]() {
        m_readBuffer.append(m_socket.readAll());
        qsizetype lineStart = 0;
        for (qsizetype end = 0; !matched && (end = m_readBuffer.indexOf('\n', lineStart)) >= 0; lineStart = end + 1) {
            // A malformed line, or an empty one, gives an empty object.
            const QJsonObject frame = QJsonDocument::fromJson(m_readBuffer.sliced(lineStart, end - lineStart)).object();
            if (frame.value(QLatin1String(PhosphorIpc::Field::Type)).toString()
                == QLatin1String(PhosphorIpc::ResponseType::Event)) {
                if (onEvent) {
                    onEvent(frame);
                }
                continue;
            }
            // An error without an id answers no request.
            const QJsonValue id = frame.value(QLatin1String(PhosphorIpc::Field::Id));
            if (id.isDouble() && id.toInteger() == expectedId) {
                matched = frame;
                loop.quit();
            }
        }
        m_readBuffer.remove(0, lineStart);
    };

    auto onReadyRead = QObject::connect(&m_socket, &QLocalSocket::readyRead, &loop, drain);
    auto onDisconnected = QObject::connect(&m_socket, &QLocalSocket::disconnected, &loop, &QEventLoop::quit);

    m_socket.write(PhosphorIpc::writeLine(req));
    m_socket.flush();

    // Drain any bytes that arrived before our readyRead handler
    // was connected. Without this the loop can deadlock when the
    // server's reply landed between the connectToServer call and
    // the QObject::connect above (rare but possible on a busy
    // socket).
    drain();
    if (!matched) {
        if (timeoutMs > 0) {
            timeout.start(timeoutMs);
        }
        // flush() can end the connection. The loop would not see it any more.
        if (m_socket.state() == QLocalSocket::ConnectedState) {
            loop.exec();
        }
    }

    QObject::disconnect(onReadyRead);
    QObject::disconnect(onDisconnected);

    if (!matched) {
        if (m_socket.state() != QLocalSocket::ConnectedState) {
            m_failure = Failure::ConnectionLost;
            m_errorMessage = QStringLiteral("server disconnected before responding");
        } else {
            m_failure = Failure::TimedOut;
            m_errorMessage = QStringLiteral("timed out waiting for response (%1ms)").arg(timeoutMs);
        }
        return std::nullopt;
    }
    return matched;
}

QString Client::errorMessage() const
{
    return m_errorMessage;
}

Client::Failure Client::failure() const
{
    return m_failure;
}

bool Client::isConnected() const
{
    return m_socket.state() == QLocalSocket::ConnectedState;
}

} // namespace PhosphorIpcCli
