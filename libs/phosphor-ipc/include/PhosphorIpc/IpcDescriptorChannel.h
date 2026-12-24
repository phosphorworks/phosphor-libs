// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <PhosphorIpc/UniqueFd.h>
#include <PhosphorIpc/phosphoripccore_export.h>

#include <QObject>
#include <QString>
#include <QtCore/qtclasshelpermacros.h>

#include <memory>
#include <span>
#include <vector>

namespace PhosphorIpc {

// Two classes that pass file descriptors beside the calls of an IpcRouter,
// whose lines of JSON cannot carry them. The channel has a socket of its own.
// A client sends its descriptors there, and gets a token. It then puts the
// token into a normal call, and the target takes the descriptors with it:
//
//     // The client
//     const int descriptor = memory.get();
//     const QString token = m_descriptors.send({&descriptor, 1});
//     ipc.call(target, QStringLiteral("setImage"), {token, width, height}, onReply);
//
//     // The target, which is an IpcCallContext
//     Q_INVOKABLE void setImage(const QString& token, int width, int height)
//     {
//         std::vector<UniqueFd> descriptors = m_descriptors.take(token, connectionPid());
//         if (descriptors.size() != 1) { ... an error reply ... }
//
//   - The order of the calls is the order of send(), for each client. The
//     message of a call that fails before take(), for example with
//     SESSION_LOCKED, stays, and the take() for a later message of the same
//     client closes it. So a call takes its descriptors before it returns, and
//     two threads or two IpcClients do not use one IpcDescriptorClient. Call
//     send() directly before the call. Take several tokens of one call in the
//     order of send(). A QVariantMap or a QJsonObject sorts by its keys, so
//     pass the tokens in a list.
//   - Call send() only while the IpcClient is connected. In the server
//     program, call listen() after the IpcRouter listens and has its targets.
//   - About 64 messages fit in a burst. A program with more to send, such as an
//     overview with many windows, sends the rest again when send() fails.
//   - No function of the two classes waits for the other program. The server
//     closes the descriptors that nobody takes, and the close of some types
//     can take time, for example of a TCP socket with SO_LINGER. This holds
//     for each descriptor that comes from another program.
//   - A descriptor comes from another program. Check its type and its size
//     before its use. The other program can also shrink or change a memory
//     file later, unless the file has the seals against it.
//   - Only Linux gives the process of a connection. On another system the
//     server refuses each client.

// send() refuses more descriptors.
inline constexpr int MaxDescriptorsPerMessage = 4;

// The end of the program that takes the descriptors. Use it on one thread.
class PHOSPHORIPCCORE_EXPORT IpcDescriptorServer : public QObject
{
    Q_OBJECT
public:
    // How long a message waits at least. Then the server closes its
    // descriptors, with a warning. The event loop looks for old messages once in
    // this time, so a message can wait two times as long.
    static constexpr int DescriptorLifetimeMs = 2000;
    // Of one process, one for each IpcDescriptorClient. The server closes one
    // past the limit, and the descriptors that it brings.
    static constexpr int MaxConnectionsPerProcess = 16;

    explicit IpcDescriptorServer(QObject* parent = nullptr);
    // Closes the descriptors that nobody took, and removes the socket file.
    ~IpcDescriptorServer() override;
    Q_DISABLE_COPY_MOVE(IpcDescriptorServer)

    // An absolute path in a directory that exists. The socket has the mode
    // 0600. It replaces the socket of a server that crashed, and never the one
    // of a server that runs. False, with a warning, on a failure.
    [[nodiscard]] bool listen(const QString& socketPath);

    // The descriptors that the process `connectionPid` sent with `token`, in
    // their order, and only the first time. Give it
    // IpcCallContext::connectionPid(). It closes the older messages of the same
    // client. Empty for another token or process, which closes nothing, and
    // when the server closed the descriptors already. It reads the socket, so
    // it does not matter whether the event loop sees the call or the
    // descriptors first.
    [[nodiscard]] std::vector<UniqueFd> take(const QString& token, qint64 connectionPid);

private:
    struct Private;
    std::unique_ptr<Private> d;
};

// The end of the program that sends the descriptors. Use it on one thread, and
// in the process that makes the calls.
class PHOSPHORIPCCORE_EXPORT IpcDescriptorClient : public QObject
{
    Q_OBJECT
public:
    // send() connects, and connects again after a restart of the server.
    explicit IpcDescriptorClient(const QString& socketPath, QObject* parent = nullptr);
    ~IpcDescriptorClient() override;
    Q_DISABLE_COPY_MOVE(IpcDescriptorClient)

    // Sends 1 to MaxDescriptorsPerMessage descriptors, and returns the token
    // for the call. The caller still owns its descriptors, and can close them
    // at once. Make the call directly after it, because the server keeps the
    // descriptors only for a short time. Empty when there is no server or when
    // it runs as another user. Also empty when the socket is full, which is
    // after about 64 messages that no call took, until their time ends. A
    // warning tells each problem one time until the next success.
    [[nodiscard]] QString send(std::span<const int> descriptors);

private:
    struct Private;
    std::unique_ptr<Private> d;
};

} // namespace PhosphorIpc
