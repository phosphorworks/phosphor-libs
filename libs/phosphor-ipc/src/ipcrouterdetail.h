// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <PhosphorIpc/IpcProtocol.h>

#include <QByteArray>
#include <QMetaClassInfo>
#include <QMetaMethod>
#include <QMetaObject>
#include <QObject>
#include <QString>
#include <QVariant>
#include <QtTypes>

#include <cstring>
#include <functional>

class QLocalSocket;

// Private detail header shared between ipcrouter.cpp and
// ipcrouterdispatch.cpp. Holds the meta-helpers, so both translation
// units agree on the introspection floor (QObject's built-in methods,
// dropped from the wire-callable surface) and the access filter (Public
// only), and the router's per-connection resource caps, kept together
// so the limits a client can run into are listed in one place (the
// deferred-call cap, which targets document, is public in IpcRouter.h).
// The clients (ipcclient.cpp, ipcreconnectingclient.cpp,
// singleinstancesocket.cpp and cli/client.cpp of PhosphorIpcCli) take the
// socket helpers from here, and so does ipcdescriptorchannel.cpp.
// Not installed; consumers see only the public IpcRouter API.
namespace PhosphorIpc::detail {

// Per-socket subscription cap. Bounds the amplification factor a
// single client can pin on broadcastEvent.
inline constexpr int MaxSubscriptionsPerSocket = 256;

// Cap on frames dispatched per batch of IpcRouter::readFrames. A peer
// that pipelines thousands of frames in a single burst would otherwise
// let the dispatch loop monopolise the event loop and starve other
// connections. When the cap is hit and more lines remain, the router
// schedules the next batch via a queued invocation, yielding to the
// event loop between batches.
inline constexpr int MaxFramesPerReadyRead = 64;

// Maximum number of CONSECUTIVE malformed frames a peer may send
// before the router force-closes the connection. The (N+1)-th
// consecutive malformed frame triggers the close (i.e. the cap is
// "the largest run we tolerate"). A well-formed frame anywhere in
// the stream resets the counter; we only close on sustained
// garbage, not on a one-off bad line.
inline constexpr int MaxConsecutiveMalformedFrames = 16;

// Write-side cap on the events queued to one connection, symmetric to
// the read-side line cap (IpcRouter::setMaxRequestLineBytes). A client that never
// reads from its socket would otherwise let the router's pending-write
// queue for it grow without bound as events pile up. 16 MiB, 16x the
// default of the read cap, because event payloads can legitimately be larger than
// request lines and a slow consumer is more common than a malformed
// client. broadcastEvent and sendEvent check it before each event and
// close a connection that is further behind. Replies are not checked:
// there is one per request, so the client's own requests bound them.
inline constexpr qint64 MaxBytesToWrite = 16 * 1024 * 1024;

// The cap on deferred calls per connection is public, since a target's
// client can run into it: IpcRouter::MaxPendingCallsPerConnection.

// What the kernel tells about the process at the other end of `socket`
// (SO_PEERCRED): its process ID, 0 when the platform or the socket gives
// none, and whether it runs as another user than this process.
struct PeerCredentials
{
    qint64 pid = 0;
    bool otherUser = false;
};
// Exported for the command-line client, which has a socket of its own.
[[nodiscard]] PHOSPHORIPCCORE_EXPORT PeerCredentials peerCredentials(const QLocalSocket& socket);
[[nodiscard]] PeerCredentials peerCredentials(int descriptor);

// A socket file that this process made. The device and the inode tell it from
// a file that took the path later.
struct SocketFile
{
    QByteArray path = {};
    quint64 device = 0;
    quint64 inode = 0;
};
// Makes a socket file of mode 0600 at `path`, without the umask. `listen`
// listens on the path that it gets, or sets `*error` and returns false. After
// a false of this function the caller closes the socket.
[[nodiscard]] bool listenPrivately(const QString& path, const std::function<bool(const QString&)>& listen,
                                   SocketFile* file, QString* error);
// Removes the file, unless another one took the path, and forgets it.
void removeSocketFile(SocketFile& file);

// A socket that connects waits for a place in the queue of the server, which
// is full (EAGAIN). QLocalSocket then tries again without a pause, because the
// kernel reports such a socket as ready. So its users abort the attempt, and
// try again after this time in milliseconds.
inline constexpr int FullQueueRetryMs = 20;

// Where QLocalServer and QLocalSocket put the socket of `name`: a path as it
// is, and any other name in the temporary directory.
[[nodiscard]] QString socketFilePath(const QString& name);

// First method index that counts as user-declared on `object`.
// For a plain QObject-derived target the floor is QObject's own
// methodCount (filters destroyed, objectNameChanged, deleteLater,
// etc.). For a wrapper class, which marks itself with the class info
// "PhosphorIpc.Wrapper" (IpcTarget of the QML library), the floor is the
// wrapper's methodCount. Its own infrastructure methods, notably
// IpcTarget::emitEvent, a Q_INVOKABLE called by QML to inject events
// into the router, then do NOT become wire-callable on every instance.
// The mark keeps the QML library out of this one. The schema generator and
// IpcRouter::ensureTargetCache both call this helper so they
// advertise and dispatch the SAME set of methods, preventing
// wire/schema drift that would let a remote client invoke methods
// the schema never advertised.
[[nodiscard]] inline int firstUserMethodIndex(const QObject* object)
{
    for (const QMetaObject* meta = object->metaObject(); meta; meta = meta->superClass()) {
        for (int i = meta->classInfoOffset(); i < meta->classInfoCount(); ++i) {
            if (std::strcmp(meta->classInfo(i).name(), "PhosphorIpc.Wrapper") == 0) {
                return meta->methodCount();
            }
        }
    }
    return QObject::staticMetaObject.methodCount();
}

// `value` in the form that its registered converter gives it, for a type
// that has one (registerVariantConverter), also inside a list, a map or a
// hash. Else `value` as it is. Sets `*tooDeep`, and gives an invalid value,
// for a value with more than MaxVariantNesting levels.
[[nodiscard]] QVariant convertRegistered(const QVariant& value, bool* tooDeep);
// variantToJson(), which sets `*tooDeep` in place of the warning.
[[nodiscard]] QJsonValue variantToJson(const QVariant& value, bool* tooDeep);

// True when a class nearer to the object's own class declares a method of
// the same name as `method`. Such a declaration hides every declaration
// of the name in the classes below it, whatever its parameters, as a
// declaration in a derived class does in C++ and a function of a derived
// component does in QML. Without this rule the router would call the
// function of a base component where QML itself calls the one that
// replaced it. A non-public declaration hides too: a subclass that makes
// a method protected takes it off the wire.
[[nodiscard]] inline bool isHiddenMethod(const QMetaObject* meta, const QMetaMethod& method)
{
    const QMetaObject* level = method.enclosingMetaObject();
    const QByteArray name = method.name();
    for (int i = meta->methodCount() - 1; i > method.methodIndex(); --i) {
        const QMetaMethod other = meta->method(i);
        if (other.methodType() != QMetaMethod::Signal && other.enclosingMetaObject() != level && other.name() == name) {
            return true;
        }
    }
    return false;
}

} // namespace PhosphorIpc::detail
