// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpc/IpcRouter.h>

#include "ipcrouterdetail.h"

#include <PhosphorIpc/IpcCallContext.h>
#include <PhosphorIpc/IpcPendingReply.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcSchemaGenerator.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFloat16>
#include <QGenericArgument>
#include <QGenericReturnArgument>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMetaMethod>
#include <QMetaObject>
#include <QMetaProperty>
#include <QMetaType>
#include <QScopeGuard>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QThread>
#include <QTimer>
#include <QUtf8StringView>
#include <QVariant>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdlib> // mkdtemp
#include <functional>
#include <limits>
#include <optional>
#include <system_error>
#include <utility>

#include <sys/socket.h> // getsockopt, SO_PEERCRED
#include <sys/stat.h> // chmod, lstat
#include <sys/un.h> // sockaddr_un
#include <unistd.h> // geteuid, link, unlink, rmdir

namespace PhosphorIpc {

namespace {

// Whether @p path is a socket that a crashed router of this user left:
// a socket file of this user that refuses a connection. Only a refusal
// proves that nothing listens. A listener whose backlog is full (its
// process busy) does not answer the probe in time and reports no
// error, and a file that is not a socket also refuses: neither may be
// removed.
bool isStaleSocket(const QString& path)
{
    struct stat info{};
    if (::lstat(QFile::encodeName(path).constData(), &info) != 0 || !S_ISSOCK(info.st_mode)
        || info.st_uid != ::getuid()) {
        return false;
    }
    QLocalSocket probe;
    probe.connectToServer(path);
    if (probe.waitForConnected(200)) {
        probe.abort();
        return false;
    }
    return probe.error() == QLocalSocket::ConnectionRefusedError;
}

// False when `value` is a number that the integer or float type
// `expected` cannot hold. QVariant::convert() succeeds for such a number
// and wraps it: 4294967297 becomes 1 for an int, and -1 becomes
// 4294967295 for an unsigned int. True for a value that is no number,
// and for a type that is no number type: convert() judges those.
bool numberFits(const QVariant& value, QMetaType expected)
{
    bool fromSigned = false;
    bool fromUnsigned = false;
    switch (value.typeId()) {
    case QMetaType::Int:
    case QMetaType::Short:
    case QMetaType::Long:
    case QMetaType::LongLong:
    case QMetaType::SChar:
    case QMetaType::Char:
        fromSigned = true;
        break;
    case QMetaType::UInt:
    case QMetaType::UShort:
    case QMetaType::ULong:
    case QMetaType::ULongLong:
    case QMetaType::UChar:
        fromUnsigned = true;
        break;
    case QMetaType::Double:
    case QMetaType::Float:
    case QMetaType::Float16:
        break;
    default:
        return true;
    }

    // The range of an integer type: its minimum as a signed number and
    // its maximum as an unsigned one, which between them hold every
    // 64-bit limit.
    struct Range
    {
        qint64 min;
        quint64 max;
    };
    const auto rangeOf = [](auto limits) {
        return Range{static_cast<qint64>(limits.min()), static_cast<quint64>(limits.max())};
    };
    Range range{};
    switch (expected.id()) {
    case QMetaType::Int:
        range = rangeOf(std::numeric_limits<int>());
        break;
    case QMetaType::UInt:
        range = rangeOf(std::numeric_limits<unsigned int>());
        break;
    case QMetaType::Short:
        range = rangeOf(std::numeric_limits<short>());
        break;
    case QMetaType::UShort:
        range = rangeOf(std::numeric_limits<unsigned short>());
        break;
    case QMetaType::Long:
        range = rangeOf(std::numeric_limits<long>());
        break;
    case QMetaType::ULong:
        range = rangeOf(std::numeric_limits<unsigned long>());
        break;
    case QMetaType::LongLong:
        range = rangeOf(std::numeric_limits<qlonglong>());
        break;
    case QMetaType::ULongLong:
        range = rangeOf(std::numeric_limits<qulonglong>());
        break;
    case QMetaType::SChar:
        range = rangeOf(std::numeric_limits<signed char>());
        break;
    case QMetaType::UChar:
        range = rangeOf(std::numeric_limits<unsigned char>());
        break;
    case QMetaType::Char:
        range = rangeOf(std::numeric_limits<char>());
        break;
    case QMetaType::Float: {
        if (fromSigned || fromUnsigned) {
            return true;
        }
        const double d = value.toDouble();
        return !std::isfinite(d) || std::fabs(d) <= static_cast<double>(std::numeric_limits<float>::max());
    }
    case QMetaType::Float16: {
        // Also for an integer: the largest qfloat16 is 65504.
        const double d = value.toDouble();
        return !std::isfinite(d) || std::fabs(d) <= static_cast<double>(std::numeric_limits<qfloat16>::max());
    }
    default:
        return true;
    }

    if (fromSigned) {
        const qint64 number = value.toLongLong();
        return number >= range.min && (number < 0 || static_cast<quint64>(number) <= range.max);
    }
    if (fromUnsigned) {
        return value.toULongLong() <= range.max;
    }
    // convert() rounds a number with a fraction to the nearest integer.
    // The bounds are open by half a unit, so that a number passes exactly
    // when its rounded value is in the range.
    const double d = value.toDouble();
    if (!std::isfinite(d)) {
        return false;
    }
    // For a 64-bit type the half unit is lost in the bound itself. The
    // lower bound, -2^63, is then a double that fits, so it is closed.
    // The upper bound rounds up to 2^64 or 2^63, which does not fit, so
    // it stays open.
    const long double number = d;
    const long double lower = static_cast<long double>(range.min) - 0.5L;
    const bool lowerIsExact = lower == static_cast<long double>(range.min);
    return (lowerIsExact ? number >= lower : number > lower) && number < static_cast<long double>(range.max) + 0.5L;
}

QString errnoMessage(int error)
{
    return QString::fromStdString(std::generic_category().message(error));
}

// Lower-case ASCII letters, digits and '-', starting with a letter: a
// name that is safe in a file name and in an environment variable.
bool isAppName(const QString& name)
{
    if (name.isEmpty() || name.front() < QLatin1Char('a') || name.front() > QLatin1Char('z')) {
        return false;
    }
    return std::all_of(name.cbegin(), name.cend(), [](QChar c) {
        return (c >= QLatin1Char('a') && c <= QLatin1Char('z')) || (c >= QLatin1Char('0') && c <= QLatin1Char('9'))
            || c == QLatin1Char('-');
    });
}

// The socket that the environment names for the valid app name `appName`.
QString socketFromEnvironment(const QString& appName)
{
    return qEnvironmentVariable(IpcRouter::socketEnvironmentVariable(appName).toLatin1().constData());
}

// The id of a new client connection. One counter for the process, so that
// an id is never reused, not even by another router (which may live on
// another thread, hence the atomic). 0 is never handed out: it means "no
// connection".
quint64 nextConnectionId()
{
    static std::atomic<quint64> last{0};
    return ++last;
}

} // namespace

IpcRouter::IpcRouter(QObject* parent)
    : QObject(parent)
{
}

IpcRouter::~IpcRouter()
{
    stop();
    // The event loop will not run for this router again: tell about the
    // connections stop() closed (and any closed before it that the loop
    // has not got to) now.
    announceClosedConnections();
}

// Listens on `path` with a socket file of mode 0600, without the umask:
// the umask is one for the whole process, and every file that another
// thread made while it was changed would get it. The socket is bound in
// a new directory beside `path`, which mkdtemp() makes 0700, so nobody
// else can reach it while it has the umask's mode. It is made 0600 there
// and then linked to `path`, which keeps its inode. link() never replaces
// a file, so a live listener keeps its path, and only a stale socket
// (isStaleSocket) is removed for this one.
bool detail::listenPrivately(const QString& path, const std::function<bool(const QString&)>& listen, SocketFile* file,
                             QString* error)
{
    const QByteArray target = QFile::encodeName(path);
    // link() takes a longer path, which no client can connect to.
    if (static_cast<size_t>(target.size()) >= sizeof(sockaddr_un::sun_path)) {
        *error = errnoMessage(ENAMETOOLONG);
        return false;
    }
    QByteArray directory = QFile::encodeName(QFileInfo(path).absolutePath()) + "/.ipc-XXXXXX";
    if (!::mkdtemp(directory.data())) {
        *error = errnoMessage(errno);
        return false;
    }
    const QByteArray privateSocket = directory + "/s";
    // Linked or not, the private name and its directory go.
    const auto removePrivate = qScopeGuard([&directory, &privateSocket] {
        ::unlink(privateSocket.constData());
        ::rmdir(directory.constData());
    });
    if (!listen(QFile::decodeName(privateSocket))) {
        return false;
    }
    struct stat bound{};
    int failure = 0;
    if (::chmod(privateSocket.constData(), 0600) != 0 || ::lstat(privateSocket.constData(), &bound) != 0) {
        failure = errno;
    } else if (::link(privateSocket.constData(), target.constData()) != 0) {
        failure = errno;
        if (failure == EEXIST && isStaleSocket(path)) {
            ::unlink(target.constData());
            failure = ::link(privateSocket.constData(), target.constData()) == 0 ? 0 : errno;
        }
    }
    if (failure != 0) {
        *error = failure == EEXIST ? QStringLiteral("the path is in use") : errnoMessage(failure);
        return false;
    }
    *file = {target, static_cast<quint64>(bound.st_dev), static_cast<quint64>(bound.st_ino)};
    return true;
}

void detail::removeSocketFile(SocketFile& file)
{
    struct stat info{};
    if (!file.path.isEmpty() && ::lstat(file.path.constData(), &info) == 0
        && static_cast<quint64>(info.st_dev) == file.device && static_cast<quint64>(info.st_ino) == file.inode) {
        ::unlink(file.path.constData());
    }
    file = {};
}

QString detail::socketFilePath(const QString& name)
{
    if (name.startsWith(QLatin1Char('/'))) {
        return name;
    }
    return QDir::cleanPath(QDir::tempPath()) + QLatin1Char('/') + name;
}

// struct ucred is Linux's: the BSDs that have SO_PEERCRED answer it with
// another struct, and there the socket mode is the only check.
detail::PeerCredentials detail::peerCredentials(const QLocalSocket& socket)
{
    return peerCredentials(static_cast<int>(socket.socketDescriptor()));
}

detail::PeerCredentials detail::peerCredentials(int descriptor)
{
#if defined(__linux__) && defined(SO_PEERCRED)
    if (descriptor < 0) {
        return {};
    }
    struct ucred credentials{};
    socklen_t length = sizeof(credentials);
    if (::getsockopt(descriptor, SOL_SOCKET, SO_PEERCRED, &credentials, &length) != 0
        || length != sizeof(credentials)) {
        return {};
    }
    return {credentials.pid, credentials.uid != ::geteuid()};
#else
    Q_UNUSED(descriptor)
    return {};
#endif
}

QString IpcRouter::defaultSocketPath(const QString& appName)
{
    if (!isAppName(appName)) {
        qWarning("PhosphorIpc::IpcRouter: '%s' is not an app name", qPrintable(appName));
        return {};
    }
    const QString xdg = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (xdg.isEmpty()) {
        return {};
    }
    return QDir(xdg).filePath(appName + QStringLiteral(".sock"));
}

QString IpcRouter::socketEnvironmentVariable(const QString& appName)
{
    if (!isAppName(appName)) {
        qWarning("PhosphorIpc::IpcRouter: '%s' is not an app name", qPrintable(appName));
        return {};
    }
    QString name = appName.toUpper();
    name.replace(QLatin1Char('-'), QLatin1Char('_'));
    return name + QStringLiteral("_SOCKET");
}

QString IpcRouter::displayName(const QString& waylandDisplay, const QString& runtimeDirectory)
{
    QString display = waylandDisplay;
    if (!runtimeDirectory.isEmpty()) {
        const QString prefix =
            runtimeDirectory.endsWith(QLatin1Char('/')) ? runtimeDirectory : runtimeDirectory + QLatin1Char('/');
        if (display.startsWith(prefix)) {
            display.remove(0, prefix.size());
        }
    }
    QByteArray bytes = display.toUtf8();
    if (bytes.startsWith('/')) {
        bytes.remove(0, 1);
    }
    for (char& c : bytes) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'
            || c == '_' || c == '.';
        if (!plain) {
            c = '_';
        }
    }
    return bytes.isEmpty() ? QStringLiteral("wayland-0") : QString::fromLatin1(bytes);
}

QString IpcRouter::displaySocketPath(const QString& appName)
{
    if (!isAppName(appName)) {
        qWarning("PhosphorIpc::IpcRouter: '%s' is not an app name", qPrintable(appName));
        return {};
    }
    // As the XDG base directory specification asks, a relative runtime
    // directory is ignored: it would follow the working directory.
    QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (!runtime.startsWith(QLatin1Char('/'))) {
        return {};
    }
    while (runtime.size() > 1 && runtime.endsWith(QLatin1Char('/'))) {
        runtime.chop(1);
    }
    const QString name = appName + QLatin1Char('-') + displayName(qEnvironmentVariable("WAYLAND_DISPLAY"), runtime)
        + QStringLiteral(".sock");
    // The trimmed runtime directory ends with '/' only when it is "/".
    if (!runtime.endsWith(QLatin1Char('/'))) {
        runtime += QLatin1Char('/');
    }
    const QString path = runtime + name;
    if (static_cast<size_t>(path.toUtf8().size()) >= sizeof(sockaddr_un::sun_path)) {
        return {};
    }
    return path;
}

QString IpcRouter::socketPathForApp(const QString& appName)
{
    if (!isAppName(appName)) {
        // With the warning about the name.
        return defaultSocketPath(appName);
    }
    const QString fromEnvironment = socketFromEnvironment(appName);
    return fromEnvironment.isEmpty() ? defaultSocketPath(appName) : fromEnvironment;
}

QString IpcRouter::displaySocketPathForApp(const QString& appName)
{
    if (!isAppName(appName)) {
        return displaySocketPath(appName);
    }
    const QString fromEnvironment = socketFromEnvironment(appName);
    return fromEnvironment.isEmpty() ? displaySocketPath(appName) : fromEnvironment;
}

bool IpcRouter::start(const QString& socketPath)
{
    Q_ASSERT(thread() == QThread::currentThread());
    if (m_server) {
        qWarning("PhosphorIpc::IpcRouter::start: already started on '%s'", qPrintable(m_socketPath));
        return false;
    }
    const QString& resolved = socketPath;
    if (resolved.isEmpty()) {
        qWarning("PhosphorIpc::IpcRouter::start: no socket path");
        return false;
    }
    // We do NOT use setSocketOptions(UserAccessOption): with it
    // QLocalServer renames its socket over whatever is at the path, also
    // over another live listener's. listenPrivately gives the 0600 mode
    // and keeps a live listener's path. $XDG_RUNTIME_DIR is 0700 on
    // systemd systems; the mode protects the socket where it is not, for
    // a runtime directory such as /tmp.
    m_server = std::make_unique<QLocalServer>(this);
    const QString file = detail::socketFilePath(resolved);
    detail::SocketFile bound;
    QString error;
    const auto listen = [this, &error](const QString& path) {
        if (m_server->listen(path)) {
            return true;
        }
        error = m_server->errorString();
        return false;
    };
    if (!detail::listenPrivately(file, listen, &bound, &error)) {
        qWarning("PhosphorIpc::IpcRouter::start: listen() failed for '%s': %s", qPrintable(resolved),
                 qPrintable(error));
        m_server.reset();
        return false;
    }
    m_socketFile = bound.path;
    m_socketDevice = bound.device;
    m_socketInode = bound.inode;
    m_socketPath = resolved;
    QObject::connect(m_server.get(), &QLocalServer::newConnection, this, &IpcRouter::handleNewConnection);
    return true;
}

void IpcRouter::stop()
{
    stop(StopMode::Abort);
}

void IpcRouter::stop(StopMode mode, int flushTimeoutMs)
{
    Q_ASSERT(thread() == QThread::currentThread());
    // Forget every connection first, then close the sockets. The closes
    // are booked here, once, after the sockets are closed.
    QList<quint64> closed = m_socketByConnectionId.keys();
    std::sort(closed.begin(), closed.end());
    uncountAllSubscriptions();
    m_subscriptionsBySocket.clear();
    m_malformedCountBySocket.clear();
    m_connectionBySocket.clear();
    m_socketByConnectionId.clear();
    m_pendingCalls.clear();
    m_pendingTokensByConnection.clear();
    if (m_server) {
        // The server deletes its child sockets when it goes, at once. A
        // target method may run stop() while a dispatch on one of them is
        // on the stack, so the router takes the sockets over, closes them
        // and deletes them through retireSocket, after any such dispatch
        // unwinds. Their handlers go first: the bookkeeping that
        // handleClientDisconnected would do is done above.
        const QList<QLocalSocket*> sockets = m_server->findChildren<QLocalSocket*>(Qt::FindDirectChildrenOnly);
        for (QLocalSocket* socket : sockets) {
            QObject::disconnect(socket, nullptr, this, nullptr);
            if (mode == StopMode::Flush && socket->state() == QLocalSocket::ConnectedState) {
                flushAndClose(socket, flushTimeoutMs);
                continue;
            }
            socket->setParent(this);
            socket->abort();
            retireSocket(socket);
        }
        m_server->close();
        m_server.reset();
        // QLocalServer removes the name it listened on, the private one,
        // which is gone already. The public name goes here, unless another
        // file took the path meanwhile.
        detail::SocketFile bound{m_socketFile, m_socketDevice, m_socketInode};
        detail::removeSocketFile(bound);
        m_socketFile.clear();
    }
    m_socketPath.clear();
    for (const quint64 id : std::as_const(closed)) {
        connectionGone(id);
    }
}

QString IpcRouter::socketPath() const
{
    return m_socketPath;
}

void IpcRouter::setMaxConnections(int max)
{
    Q_ASSERT(thread() == QThread::currentThread());
    m_maxConnections = std::max(0, max);
}

int IpcRouter::maxConnections() const
{
    return m_maxConnections;
}

void IpcRouter::setMaxRequestLineBytes(qint64 bytes)
{
    // 0 is no limit for a read buffer.
    m_maxRequestLineBytes = std::max<qint64>(1, bytes);
    // From the event loop: a pass closes a connection whose line is too long
    // now, and this function can run inside a call of a connection.
    for (auto it = m_connectionBySocket.keyBegin(); it != m_connectionBySocket.keyEnd(); ++it) {
        readLater(*it);
    }
}

qint64 IpcRouter::maxRequestLineBytes() const
{
    return m_maxRequestLineBytes;
}

int IpcRouter::connectionCount() const
{
    return static_cast<int>(m_connectionBySocket.size());
}

bool IpcRouter::registerTarget(const QString& name, QObject* object)
{
    Q_ASSERT(thread() == QThread::currentThread());
    if (name.isEmpty()) {
        qWarning("PhosphorIpc::IpcRouter::registerTarget: empty name ignored");
        return false;
    }
    if (!object) {
        qWarning("PhosphorIpc::IpcRouter::registerTarget: null object for '%s' ignored", qPrintable(name));
        return false;
    }
    if (const auto existingIt = m_targets.find(name); existingIt != m_targets.end()) {
        QObject* existing = existingIt.value().object.data();
        if (existing == object) {
            // Same name + same object is idempotent; treat as success
            // so a caller calling registerTarget twice (or two
            // wrappers wrapping the same QObject) doesn't bounce.
            return true;
        }
        if (existing) {
            qWarning("PhosphorIpc::IpcRouter::registerTarget: duplicate target '%s' ignored", qPrintable(name));
            return false;
        }
        // Prior QObject was destroyed out from under us; the
        // QPointer auto-cleared without emitting targetUnregistered
        // (QPointer clearing is silent by design). Overwrite the slot
        // in place and end the prior object's subscriptions.
        m_targets.erase(existingIt);
        dropTablesOfObject(name);
        endSubscriptionsTo(name);
    }
    TargetEntry entry;
    entry.object = QPointer<QObject>(object);
    ensureTargetCache(entry, object);
    m_targets.insert(name, std::move(entry));
    // Auto-remove the registry entry if the target QObject is
    // destroyed without an explicit unregisterTarget call.
    QObject::connect(object, &QObject::destroyed, this, [this, name]() {
        const auto it = m_targets.constFind(name);
        if (it != m_targets.constEnd() && !it.value().object) {
            m_targets.erase(it);
            dropTablesOfObject(name);
            endSubscriptionsTo(name);
            Q_EMIT targetUnregistered(name);
        }
    });
    Q_EMIT targetRegistered(name);
    return true;
}

void IpcRouter::ensureTargetCache(TargetEntry& entry, const QObject* obj)
{
    if (!obj) {
        return;
    }
    const QMetaObject* meta = obj->metaObject();
    if (!meta) {
        return;
    }
    const int count = meta->methodCount();
    if (entry.cachedMeta == meta && entry.cachedMethodCount == count) {
        return;
    }
    entry.methods.clear();
    entry.signals_.clear();
    const int first = detail::firstUserMethodIndex(obj);
    for (int i = first; i < count; ++i) {
        const QMetaMethod m = meta->method(i);
        if (m.access() != QMetaMethod::Public) {
            continue;
        }
        if (m.methodType() == QMetaMethod::Signal) {
            entry.signals_.append(m.name());
            continue;
        }
        if (detail::isHiddenMethod(meta, m)) {
            continue;
        }
        entry.methods.append(CachedMethod{m.name(), i, m.parameterCount()});
    }
    entry.cachedMeta = meta;
    entry.cachedMethodCount = count;
}

QMetaMethod IpcRouter::findCachedMethod(const TargetEntry& entry, const QMetaObject* meta, const QString& fnName,
                                        int expectedArity)
{
    if (!meta) {
        return {};
    }
    const QStringView fnView(fnName);
    int fallbackIndex = -1;
    for (const CachedMethod& cm : entry.methods) {
        if (QUtf8StringView(cm.name.constData(), cm.name.size()) != fnView) {
            continue;
        }
        if (cm.parameterCount == expectedArity) {
            return meta->method(cm.methodIndex);
        }
        if (fallbackIndex < 0) {
            fallbackIndex = cm.methodIndex;
        }
    }
    return fallbackIndex >= 0 ? meta->method(fallbackIndex) : QMetaMethod{};
}

bool IpcRouter::hasCachedSignal(const TargetEntry& entry, const QString& signalName)
{
    const QStringView sigView(signalName);
    for (const QByteArray& sig : entry.signals_) {
        if (QUtf8StringView(sig.constData(), sig.size()) == sigView) {
            return true;
        }
    }
    return false;
}

void IpcRouter::unregisterTarget(const QString& name, QObject* object)
{
    Q_ASSERT(thread() == QThread::currentThread());
    const auto it = m_targets.constFind(name);
    if (it == m_targets.constEnd()) {
        return;
    }
    // Ownership check: if the caller passed a specific QObject,
    // only unregister when the registry still binds `name` to that
    // object. A target whose registerTarget was rejected (duplicate
    // name) MUST NOT be able to tear down the legitimate owner's
    // binding when it gets destroyed. Passing nullptr opts out of
    // the check (administrative unregister path).
    if (object && it.value().object.data() != object) {
        return;
    }
    m_targets.erase(it);
    dropTablesOfObject(name);
    endSubscriptionsTo(name);
    Q_EMIT targetUnregistered(name);
}

void IpcRouter::endSubscriptionsTo(const QString& name)
{
    // Subscriptions go with their target. Each subscriber receives a
    // NO_SUCH_TARGET error under its subscription id.
    for (auto subs = m_subscriptionsBySocket.begin(); subs != m_subscriptionsBySocket.end(); ++subs) {
        QLocalSocket* socket = subs.key();
        QList<Subscription>& list = subs.value();
        for (qsizetype i = list.size() - 1; i >= 0; --i) {
            if (list.at(i).target != name) {
                continue;
            }
            if (socket && socket->state() == QLocalSocket::ConnectedState) {
                socket->write(
                    writeLine(buildError(list.at(i).subscriptionId, QString::fromUtf8(ErrorCode::NoSuchTarget),
                                         QStringLiteral("target '%1' was unregistered").arg(name))));
            }
            uncountSubscription(list.at(i));
            const qsizetype last = list.size() - 1;
            if (i != last) {
                list[i] = std::move(list[last]);
            }
            list.pop_back();
        }
    }
}

void IpcRouter::dropTablesOfObject(const QString& name)
{
    const auto drop = [&name](auto& tables) {
        const auto table = tables.constFind(name);
        if (table != tables.cend() && table->ofObject) {
            tables.erase(table);
        }
    };
    drop(m_functionInfo);
    drop(m_eventInfo);
}

template<typename Info>
void IpcRouter::setInfo(InfoTables<Info>& tables, const char* caller, const QString& targetName,
                        const QList<Info>& entries, const QObject* object)
{
    Q_ASSERT(thread() == QThread::currentThread());
    if (object) {
        if (target(targetName) != object) {
            return;
        }
        const auto table = tables.constFind(targetName);
        if (table != tables.cend() && !table->ofObject) {
            if (!entries.isEmpty()) {
                qWarning(
                    "PhosphorIpc::IpcRouter::%s: ignored the table of the target '%s', because the application gave "
                    "one for the name",
                    caller, qPrintable(targetName));
            }
            return;
        }
    }
    if (entries.isEmpty()) {
        tables.remove(targetName);
        return;
    }
    QHash<QString, Info> table;
    table.reserve(entries.size());
    for (const Info& info : entries) {
        if (info.name.isEmpty() || table.contains(info.name)) {
            qWarning("PhosphorIpc::IpcRouter::%s: ignored %s '%s' of '%s'", caller,
                     info.name.isEmpty() ? "an entry without a name" : "the second entry for", qPrintable(info.name),
                     qPrintable(targetName));
            continue;
        }
        table.insert(info.name, info);
    }
    tables.insert(targetName, InfoTable<Info>{table, object != nullptr});
}

void IpcRouter::setFunctionInfo(const QString& targetName, const QList<IpcFunctionInfo>& functions,
                                const QObject* object)
{
    setInfo(m_functionInfo, "setFunctionInfo", targetName, functions, object);
}

void IpcRouter::setEventInfo(const QString& targetName, const QList<IpcEventInfo>& events, const QObject* object)
{
    setInfo(m_eventInfo, "setEventInfo", targetName, events, object);
}

std::optional<IpcLockClass> IpcRouter::lockClassOf(const QString& targetName, const QString& fn) const
{
    const auto table = m_functionInfo.constFind(targetName);
    if (table == m_functionInfo.cend()) {
        return std::nullopt;
    }
    const auto info = table->entries.constFind(fn);
    return info == table->entries.cend() ? std::nullopt : info->lockClass;
}

namespace {

// The entries of a table, sorted by name.
template<typename Info>
QList<Info> sortedInfo(const QHash<QString, Info>& table)
{
    QList<Info> entries = table.values();
    std::sort(entries.begin(), entries.end(), [](const Info& a, const Info& b) {
        return a.name < b.name;
    });
    return entries;
}

// The signals without a parameter that tell about a property. QML makes one
// for each property, and nobody wrote it as an event.
QSet<QString> propertySignals(const QObject* object)
{
    QSet<QString> names;
    const QMetaObject* const meta = object ? object->metaObject() : nullptr;
    for (int i = 0; meta && i < meta->propertyCount(); ++i) {
        const QMetaMethod signal = meta->property(i).notifySignal();
        if (signal.isValid() && signal.parameterCount() == 0) {
            names.insert(QString::fromUtf8(signal.name()));
        }
    }
    return names;
}

// Adds each method of the schema, and each of its arguments, that the table
// does not describe. The table tells, and not the schema, which describes a
// parameter of an unknown type by itself.
template<typename Info>
void collectWithoutDescription(const QString& target, const QJsonArray& methods, const QHash<QString, Info>& table,
                               QStringList& names)
{
    for (const QJsonValue& value : methods) {
        const QJsonObject method = value.toObject();
        const QString name = method.value(QLatin1String("name")).toString();
        const QString path = target + QLatin1Char('.') + name;
        const Info info = table.value(name);
        if (info.description.isEmpty()) {
            names.append(path);
        }
        const QJsonArray params = method.value(QLatin1String("params")).toArray();
        for (qsizetype i = 0; i < params.size(); ++i) {
            const QString param = params.at(i).toObject().value(QLatin1String("name")).toString();
            const bool described =
                std::any_of(info.arguments.cbegin(), info.arguments.cend(), [&param](const IpcArgumentInfo& argument) {
                    return argument.name == param && !argument.description.isEmpty();
                });
            if (param.isEmpty() || !described) {
                names.append(QStringLiteral("%1(%2)").arg(path, param.isEmpty() ? QString::number(i + 1) : param));
            }
        }
    }
}

} // namespace

QList<IpcFunctionInfo> IpcRouter::functionInfo(const QString& targetName) const
{
    return sortedInfo(m_functionInfo.value(targetName).entries);
}

QList<IpcEventInfo> IpcRouter::eventInfo(const QString& targetName) const
{
    return sortedInfo(m_eventInfo.value(targetName).entries);
}

QStringList IpcRouter::withoutDescription() const
{
    QStringList names;
    const QStringList targets = listTargets();
    for (const QString& name : targets) {
        const QJsonObject schema = schemaFor(name);
        collectWithoutDescription(name, schema.value(QLatin1String("functions")).toArray(),
                                  m_functionInfo.value(name).entries, names);
        const QHash<QString, IpcEventInfo> events = m_eventInfo.value(name).entries;
        const QSet<QString> automatic = propertySignals(m_targets.value(name).object.data());
        QJsonArray signalsToDescribe;
        const QJsonArray schemaSignals = schema.value(QLatin1String("signals")).toArray();
        for (const QJsonValue& value : schemaSignals) {
            const QJsonObject entry = value.toObject();
            const QString signalName = entry.value(QLatin1String("name")).toString();
            const bool hasParams = !entry.value(QLatin1String("params")).toArray().isEmpty();
            if (hasParams || !automatic.contains(signalName) || events.contains(signalName)) {
                signalsToDescribe.append(value);
            }
        }
        collectWithoutDescription(name, signalsToDescribe, events, names);
    }
    names.sort();
    // The overloads of a function have one entry in the table.
    names.removeDuplicates();
    return names;
}

QStringList IpcRouter::functionsWithoutClass() const
{
    QStringList names;
    for (auto it = m_targets.cbegin(); it != m_targets.cend(); ++it) {
        const QObject* object = it.value().object.data();
        if (!object) {
            continue;
        }
        TargetEntry entry = it.value();
        ensureTargetCache(entry, object);
        for (const CachedMethod& method : std::as_const(entry.methods)) {
            const QString fn = QString::fromUtf8(method.name);
            if (!lockClassOf(it.key(), fn)) {
                names.append(it.key() + QLatin1Char('.') + fn);
            }
        }
    }
    names.sort();
    // The overloads of a function have one entry in the table.
    names.removeDuplicates();
    return names;
}

void IpcRouter::setAccessCheck(IpcAccessCheck check)
{
    Q_ASSERT(thread() == QThread::currentThread());
    m_accessCheck = std::move(check);
}

bool IpcRouter::hasAccessCheck() const
{
    return static_cast<bool>(m_accessCheck);
}

IpcAccess IpcRouter::checkAccess(const IpcCallInfo& info) const
{
    return m_accessCheck ? m_accessCheck(info) : IpcAccess{};
}

IpcRouter::CallError IpcRouter::deniedError(const IpcCallInfo& info, const IpcAccess& access)
{
    return CallError{access.code.isEmpty() ? QString::fromUtf8(ErrorCode::AccessDenied) : access.code,
                     access.message.isEmpty()
                         ? QStringLiteral("'%1.%2' is not available to this call").arg(info.target, info.function)
                         : access.message,
                     {}};
}

QStringList IpcRouter::listTargets() const
{
    QStringList ids;
    ids.reserve(m_targets.size());
    // cbegin/cend (not begin/end) so the implicitly-shared QHash
    // doesn't detach on a const accessor in the hot path.
    for (auto it = m_targets.cbegin(); it != m_targets.cend(); ++it) {
        if (it.value().object) {
            ids.append(it.key());
        }
    }
    return ids;
}

QObject* IpcRouter::target(const QString& name) const
{
    const auto it = m_targets.constFind(name);
    if (it == m_targets.constEnd()) {
        return nullptr;
    }
    return it.value().object.data();
}

QJsonObject IpcRouter::schemaFor(const QString& targetName) const
{
    // Delegate fully to the schema generator so router-direct callers
    // and the wire path agree on the unknown-target contract: an
    // unknown target returns the empty-shaped {target, functions:[],
    // signals:[]} document, not a bare {}. The wire dispatcher still
    // sends a NO_SUCH_TARGET error frame for `schema` requests on
    // unknown targets (see dispatch()); the convenience accessor
    // exposes the same shape callers would see by walking a real
    // registered target.
    return IpcSchemaGenerator::schemaFor(targetName, target(targetName), functionInfo(targetName),
                                         eventInfo(targetName));
}

QVariant IpcRouter::invoke(const QString& targetName, const QString& fn, const QVariantList& args,
                           InvokeOutcome* outcome, QString* errorMessage)
{
    CallError error;
    const QVariant result = invokeCall(targetName, fn, args, Connection{}, CallRequest{}, outcome, &error);
    if (errorMessage && !error.code.isEmpty()) {
        *errorMessage = error.message;
    }
    return result;
}

QVariant IpcRouter::invokeCall(const QString& targetName, const QString& fn, const QVariantList& args,
                               const Connection& connection, const CallRequest& request, InvokeOutcome* outcome,
                               CallError* error)
{
    Q_ASSERT(thread() == QThread::currentThread());
    const auto fail = [&](InvokeOutcome result, const char* code, const QString& message,
                          const QJsonObject& detail = {}) -> QVariant {
        if (outcome) {
            *outcome = result;
        }
        *error = CallError{QString::fromUtf8(code), message, detail};
        return {};
    };
    // The error of the access check.
    const auto refuse = [&](const CallError& refusal) -> QVariant {
        if (outcome) {
            *outcome = InvokeOutcome::Denied;
        }
        *error = refusal;
        return {};
    };
    // The error that the method gave its call. Its text and its detail are an
    // answer too, so the check comes first. An error of the router has
    // nothing to hide.
    const auto failWithCallError = [&](const IpcCallContext::Call& call, bool toldReduced) -> QVariant {
        if (!call.failedByRouter) {
            if (const std::optional<CallError> refusal = refusedAnswer(*call.info, toldReduced)) {
                return refuse(*refusal);
            }
        }
        if (outcome) {
            *outcome = InvokeOutcome::CallFailed;
        }
        *error = CallError{call.code.isEmpty() ? QString::fromUtf8(ErrorCode::CallFailed) : call.code, call.message,
                           call.detail};
        return {};
    };

    const auto targetIt = m_targets.find(targetName);
    QObject* obj = (targetIt != m_targets.end()) ? targetIt.value().object.data() : nullptr;
    if (!obj) {
        return fail(InvokeOutcome::NoSuchTarget, ErrorCode::NoSuchTarget,
                    QStringLiteral("unknown target '%1'").arg(targetName));
    }
    // Look up the overload in the target's cached flat method table.
    ensureTargetCache(targetIt.value(), obj);
    const QMetaMethod method = findCachedMethod(targetIt.value(), obj->metaObject(), fn, static_cast<int>(args.size()));
    if (!method.isValid()) {
        return fail(InvokeOutcome::NoSuchFn, ErrorCode::NoSuchFn,
                    QStringLiteral("target '%1' has no invokable method '%2'").arg(targetName, fn));
    }
    // Before anything reads the arguments, so that a refused caller learns
    // nothing about them.
    const IpcCallInfo info{targetName, fn, lockClassOf(targetName, fn), connection.id, connection.pid};
    if (info.lockClass && connection.id != 0 && !m_accessCheck && !m_warnedWithoutCheck) {
        m_warnedWithoutCheck = true;
        qWarning(
            "PhosphorIpc::IpcRouter: a client called '%s.%s', which has a lock class, but the router has no access "
            "check (setAccessCheck), so each call runs",
            qPrintable(targetName), qPrintable(fn));
    }
    const IpcAccess access = checkAccess(info);
    if (access.kind == IpcAccess::Kind::Deny) {
        return refuse(deniedError(info, access));
    }
    if (method.parameterCount() != args.size()) {
        return fail(InvokeOutcome::ArgCountMismatch, ErrorCode::InvalidArg,
                    QStringLiteral("argument count mismatch: '%1.%2' expects %3, got %4")
                        .arg(targetName, fn)
                        .arg(method.parameterCount())
                        .arg(args.size()));
    }

    // Build the arg array on the stack. Qt's invokeMethod uses 10
    // QGenericArgument slots, so coerced arguments fit without heap allocation.
    if (args.size() > MaxCallArgs) {
        return fail(InvokeOutcome::ArgCountMismatch, ErrorCode::InvalidArg,
                    QStringLiteral("argument count exceeds dispatch limit of %1").arg(MaxCallArgs));
    }
    const QMetaType variantType = QMetaType::fromType<QVariant>();
    static_assert(MaxCallArgs == 10);
    QVariant coerced[MaxCallArgs];
    QGenericArgument g[MaxCallArgs];
    const int argCount = static_cast<int>(args.size());
    // The detail of an error that one argument causes.
    const auto argumentDetail = [&method](int index) {
        const QByteArray name = method.parameterNames().value(index);
        return name.isEmpty() ? QJsonObject()
                              : QJsonObject{{QLatin1String(ErrorDetail::Argument), QString::fromUtf8(name)}};
    };
    for (int i = 0; i < argCount; ++i) {
        QVariant v = args.at(i);
        const QMetaType expected(method.parameterType(i));
        if (expected != variantType && v.metaType() != expected) {
            if (!numberFits(v, expected)) {
                return fail(InvokeOutcome::ArgConvertFailed, ErrorCode::InvalidArg,
                            QStringLiteral("arg %1 for '%2.%3': %4 is out of the range of %5")
                                .arg(i)
                                .arg(targetName, fn, v.toString(), QLatin1String(expected.name())),
                            argumentDetail(i));
            }
            const bool toUnsigned64 = expected.id() == QMetaType::ULongLong
                || (expected.id() == QMetaType::ULong && sizeof(unsigned long) == sizeof(qulonglong));
            const bool fromFloating = v.metaType().id() == QMetaType::Double || v.metaType().id() == QMetaType::Float;
            if (toUnsigned64 && fromFloating && v.toDouble() >= 9223372036854775808.0) {
                v = QVariant::fromValue(static_cast<qulonglong>(v.toDouble()));
            }
            if (!v.convert(expected)) {
                const char* incomingType = args.at(i).typeName();
                return fail(InvokeOutcome::ArgConvertFailed, ErrorCode::InvalidArg,
                            QStringLiteral("arg %1 for '%2.%3': cannot convert %4 to %5")
                                .arg(i)
                                .arg(targetName, fn, QLatin1String(incomingType ? incomingType : "<null-variant>"),
                                     QLatin1String(expected.name())),
                            argumentDetail(i));
            }
        }
        coerced[i] = std::move(v);
        g[i] = expected == variantType ? QGenericArgument("QVariant", &coerced[i])
                                       : QGenericArgument(coerced[i].typeName(), coerced[i].constData());
    }

    QVariant returnValue;
    const QMetaType returnType(method.returnMetaType());
    // Treat UnknownType the same as Void: a return type whose
    // metatype isn't registered can't be safely allocated via
    // QVariant(type, nullptr), so skip the return slot entirely
    // and let invoke() discard the value.
    // A QVariant return (an untyped QML function) writes into returnValue
    // itself, not into a variant held inside it.
    const bool variantReturn = returnType == variantType;
    if (!variantReturn && returnType.isValid() && returnType.id() != QMetaType::Void
        && returnType.id() != QMetaType::UnknownType) {
        returnValue = QVariant(returnType, nullptr);
    }
    QGenericReturnArgument ret = variantReturn ? QGenericReturnArgument("QVariant", &returnValue)
        : returnValue.isValid()                ? QGenericReturnArgument(returnValue.typeName(), returnValue.data())
                                               : QGenericReturnArgument();

    // The method runs as a wire call on its object, so that a target with an
    // IpcCallContext can fail it. The record is on this stack, not in the
    // target, which the method may delete. The outer call comes back for a
    // method that spins a nested event loop in which another call runs.
    IpcCallContext::Call call;
    call.object = dynamic_cast<const void*>(obj);
    call.outer = IpcCallContext::current();
    call.loopLevel = QThread::currentThread()->loopLevel();
    call.router = this;
    call.connectionId = connection.id;
    call.connectionPid = connection.pid;
    call.requestId = request.id;
    call.noReply = request.noReply;
    call.signalName = request.signalName;
    call.signalObject = request.object;
    call.info = &info;
    bool ok = false;
    bool resultTooDeep = false;
    {
        IpcCallContext::current() = &call;
        // Also when the method throws: the record goes away with this frame.
        const auto restore = qScopeGuard([&call] {
            IpcCallContext::current() = call.outer;
        });
        ok = method.invoke(obj, Qt::DirectConnection, ret, g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7], g[8], g[9]);
        // A JavaScript object runs its getters here, and they can ask
        // isReduced() too. So they run as a part of the call, before the
        // check.
        if (ok && returnValue.isValid() && !call.deferred && !call.failed) {
            // A direct caller gets the native type of a C++ method.
            returnValue = connection.id != 0 ? QVariant::fromValue(detail::variantToJson(returnValue, &resultTooDeep))
                                             : detail::convertRegistered(returnValue, &resultTooDeep);
        }
    }
    // The answer goes to code of this program, which can answer other calls
    // with it.
    if (connection.id == 0) {
        IpcCallContext::forgetReduced(*this);
    }
    if (!ok) {
        // QMetaMethod::invoke fails before it runs a moc-generated method,
        // so no pending reply exists then. A hand-written qt_metacall may
        // run the method and still report failure: the error below then
        // answers the call, and the pending reply has nothing left to
        // answer.
        if (call.pendingToken != 0) {
            takePendingCall(call.pendingToken);
        }
        return fail(
            InvokeOutcome::InvokeFailed, ErrorCode::InvocationFailed,
            QStringLiteral("invocation of '%1.%2' failed (QMetaMethod::invoke returned false)").arg(targetName, fn));
    }
    if (call.deferred) {
        // The call has one answer, the first one given. A method that
        // deferred and then failed the call is answered by the error now,
        // unless its pending reply answered (or abandoned) the call during
        // the method already. Taking the call out of m_pendingCalls makes
        // a later finish() on the pending reply a no-op.
        if (call.failed) {
            const std::optional<PendingCall> pending = takePendingCall(call.pendingToken);
            if (pending || call.pendingToken == 0) {
                return failWithCallError(call, call.toldReduced || (pending && pending->toldReduced));
            }
        }
        if (outcome) {
            *outcome = InvokeOutcome::Deferred;
        }
        return {};
    }
    if (call.failed) {
        return failWithCallError(call, call.toldReduced);
    }
    if (resultTooDeep) {
        return fail(InvokeOutcome::InvokeFailed, ErrorCode::InvocationFailed,
                    QStringLiteral("the result of '%1.%2' has more than %3 levels of lists and objects, or contains "
                                   "itself")
                        .arg(targetName, fn)
                        .arg(MaxVariantNesting));
    }
    // The session can lock in a nested event loop of the method. A call
    // without a result has nothing to hide. An untyped QML function without
    // a result returns an undefined value, which is null in JSON.
    if (returnValue.isValid()) {
        if (const std::optional<CallError> refusal = refusedAnswer(info, call.toldReduced)) {
            // A direct invoke() can give a container of a C++ type that is
            // too deep. It is null here, and it does hide something.
            bool tooDeep = false;
            const QJsonValue result = detail::variantToJson(returnValue, &tooDeep);
            if (tooDeep || (!result.isNull() && !result.isUndefined())) {
                return refuse(*refusal);
            }
        }
    }
    if (outcome) {
        *outcome = InvokeOutcome::Ok;
    }
    return returnValue;
}

void IpcRouter::handleNewConnection()
{
    while (m_server && m_server->hasPendingConnections()) {
        QLocalSocket* socket = m_server->nextPendingConnection();
        if (!socket) {
            continue;
        }
        // A refused socket has no handlers yet and nothing to clean up
        // but itself. A peer of another user can reach the socket only
        // where its mode does not protect it; it is refused before it
        // counts against the cap.
        const detail::PeerCredentials peer = detail::peerCredentials(*socket);
        if (peer.otherUser) {
            qWarning("PhosphorIpc::IpcRouter: refused a connection from process %lld of another user",
                     static_cast<long long>(peer.pid));
            socket->abort();
            socket->deleteLater();
            Q_EMIT connectionRefused();
            continue;
        }
        // A connection leaves m_connectionBySocket as it closes (stop()
        // clears it), so its size is the count of open ones.
        if (m_maxConnections > 0 && m_connectionBySocket.size() >= m_maxConnections) {
            socket->abort();
            socket->deleteLater();
            Q_EMIT connectionRefused();
            continue;
        }
        // Cap the per-socket kernel-side read buffer. Without this,
        // a client that opens the socket and never sends a newline
        // can pin arbitrary amounts of memory in the receive buffer
        // until canReadLine() finally returns true. readFrames also
        // enforces the same cap at the userspace-buffer layer.
        socket->setReadBufferSize(m_maxRequestLineBytes);
        const quint64 connectionId = nextConnectionId();
        m_connectionBySocket.insert(socket, Connection{connectionId, peer.pid});
        m_socketByConnectionId.insert(connectionId, socket);
        // Explicit Qt::DirectConnection: both signals fire from the
        // router's own thread (same thread as the QLocalServer), and
        // the dispatch / disconnect paths intentionally re-enter
        // router state synchronously. Spell it out so a future reader
        // doesn't assume queued semantics from AutoConnection.
        QObject::connect(
            socket, &QLocalSocket::readyRead, this,
            [this, socket]() {
                handleClientReadyRead(socket);
            },
            Qt::DirectConnection);
        QObject::connect(
            socket, &QLocalSocket::disconnected, this,
            [this, socket]() {
                handleClientDisconnected(socket);
            },
            Qt::DirectConnection);
        // Last, so that a slot finds the connection open. A slot that stops
        // the router ends the loop: m_server is gone.
        Q_EMIT connectionOpened(connectionId);
    }
}

void IpcRouter::handleClientReadyRead(QLocalSocket* socket)
{
    // A dispatch on this socket is on the stack already when a target
    // method spins a nested event loop and the queued batch kick below
    // runs inside it (Qt does not re-emit readyRead for a socket whose
    // readyRead is still being handled). Reading on would answer later
    // requests before the running one; the outer readFrames reads them
    // when the method returns.
    if (!socket || m_socketsInDispatch.contains(socket)) {
        return;
    }
    m_socketsInDispatch.append(socket);
    // Also when a method throws: a socket that stays in the list is never
    // read again.
    const auto leaveDispatch = qScopeGuard([this, socket] {
        const qsizetype dispatchIdx = m_socketsInDispatch.indexOf(socket);
        if (dispatchIdx >= 0) {
            const qsizetype last = m_socketsInDispatch.size() - 1;
            if (dispatchIdx != last) {
                m_socketsInDispatch[dispatchIdx] = m_socketsInDispatch.at(last);
            }
            m_socketsInDispatch.pop_back();
        }
        if (!m_socketsToDelete.isEmpty()) {
            const qsizetype delIdx = m_socketsToDelete.indexOf(socket);
            if (delIdx >= 0) {
                const qsizetype last = m_socketsToDelete.size() - 1;
                if (delIdx != last) {
                    m_socketsToDelete[delIdx] = m_socketsToDelete.at(last);
                }
                m_socketsToDelete.pop_back();
                socket->deleteLater();
            }
        }
    });
    readFrames(socket);
}

void IpcRouter::readLater(QLocalSocket* socket)
{
    QMetaObject::invokeMethod(
        this,
        [this, guarded = QPointer<QLocalSocket>(socket)]() {
            if (guarded) {
                handleClientReadyRead(guarded.data());
            }
        },
        Qt::QueuedConnection);
}

void IpcRouter::readFrames(QLocalSocket* socket)
{
    // Hard cap on the unframed accumulation. canReadLine() only
    // returns true once a '\n' arrives; until then bytes accumulate
    // in the QLocalSocket's userspace buffer (bounded by
    // setReadBufferSize on accept; the kernel-side
    // receive buffer may transiently hold a bit more before Qt
    // notices). Once bytesAvailable reaches the cap without a
    // newline, no more bytes will be delivered to userspace and
    // there's no way for a valid line to arrive on this connection.
    // Force the socket closed with a MALFORMED_REQUEST diagnostic;
    // handleClientDisconnected will clean up the subscription state.
    // Checked again when the lines run out: the bytes may have come in
    // while a dispatch below ran a nested event loop, whose readyRead
    // brought no new pass here, and with the buffer full none comes.
    const auto closeIfLineTooLong = [this, socket]() {
        if (socket->state() == QLocalSocket::ConnectedState && !socket->canReadLine()
            && socket->bytesAvailable() >= m_maxRequestLineBytes) {
            closeWithMalformedDiagnostic(
                socket, QStringLiteral("request line exceeds %1 bytes; closing connection").arg(m_maxRequestLineBytes));
        }
    };
    closeIfLineTooLong();
    int frames = 0;
    while (socket->canReadLine()) {
        // A prior dispatch() in this readyRead burst may have force-
        // closed the socket via abort() (oversize line, malformed-frame
        // cap). canReadLine() can still return true off bytes that
        // were buffered before the close; stop iterating so we don't
        // keep parsing into a torn-down connection.
        if (socket->state() != QLocalSocket::ConnectedState) {
            return;
        }
        QByteArray line = socket->readLine();
        if (line.size() > m_maxRequestLineBytes) {
            // Defense-in-depth: readLine returned a line that's
            // somehow larger than the cap (shouldn't happen given the
            // pre-canReadLine guard above, but Qt's behavior here is
            // documented as "up to MaxBytes" without a hard floor).
            closeWithMalformedDiagnostic(
                socket, QStringLiteral("request line exceeds %1 bytes; closing connection").arg(m_maxRequestLineBytes));
            return;
        }
        // Strip the trailing newline; QJsonDocument tolerates it
        // but we keep parsing strict.
        while (!line.isEmpty() && (line.endsWith('\n') || line.endsWith('\r'))) {
            line.chop(1);
        }
        if (line.isEmpty()) {
            continue;
        }
        dispatch(socket, line);
        if (++frames >= detail::MaxFramesPerReadyRead) {
            // Yield to the event loop so other connections (and the
            // event loop itself) aren't starved by a pipelining peer.
            // Reschedule ourselves only if data remains; readyRead
            // does NOT re-fire until new bytes arrive, so without
            // the queued kick the leftover frames would sit in the
            // buffer indefinitely.
            if (socket->canReadLine()) {
                readLater(socket);
                return;
            }
            break;
        }
    }
    // Only a part of a line is left. A new limit goes to the socket here,
    // and not earlier: with more bytes in its buffer than the limit, Qt
    // reads no more from it and reports nothing, not even its end. Now the
    // part is shorter than the limit, or the connection closes.
    socket->setReadBufferSize(m_maxRequestLineBytes);
    closeIfLineTooLong();
}

void IpcRouter::handleClientDisconnected(QLocalSocket* socket)
{
    if (!socket) {
        return;
    }
    // Drop the socket's subscription list, broadcastEvent skips
    // disconnected sockets anyway, but we explicitly free the
    // record so memory doesn't grow with churn. The malformed-frame
    // counter is the same shape; clear it too so the per-socket
    // map size stays bounded by live connections.
    const QList<Subscription> subscriptions = m_subscriptionsBySocket.take(socket);
    for (const Subscription& subscription : subscriptions) {
        uncountSubscription(subscription);
    }
    m_malformedCountBySocket.remove(socket);
    // The connection's id goes, so sendEvent and pending replies find it
    // closed, and so do its deferred calls, whose answers have nowhere to
    // go. stop() forgets its sockets and books their closes itself.
    const quint64 connectionId = m_connectionBySocket.take(socket).id;
    if (connectionId != 0) {
        m_socketByConnectionId.remove(connectionId);
        const QSet<quint64> tokens = m_pendingTokensByConnection.take(connectionId);
        for (const quint64 token : tokens) {
            m_pendingCalls.remove(token);
        }
        connectionGone(connectionId);
    }
    retireSocket(socket);
}

void IpcRouter::retireSocket(QLocalSocket* socket)
{
    // A deleteLater() made inside a nested event loop runs in that loop,
    // so a socket closed while a target method spins one would be freed
    // under the dispatch that runs the method. handleClientReadyRead
    // deletes such a socket when the dispatch unwinds.
    if (m_socketsInDispatch.contains(socket)) {
        if (!m_socketsToDelete.contains(socket)) {
            m_socketsToDelete.append(socket);
        }
        return;
    }
    socket->deleteLater();
}

void IpcRouter::flushAndClose(QLocalSocket* socket, int flushTimeoutMs)
{
    // The socket writes on without the router, which may be destroyed
    // before the client has taken the bytes, so it has no parent. Once it
    // is closed it is deleted through retireSocket while the router lives:
    // stop() inside a target method may run this for the socket whose
    // dispatch is on the stack, and a nested event loop that the method
    // spins may see the close.
    socket->setParent(nullptr);
    const QPointer<IpcRouter> router(this);
    const auto retire = [router, socket]() {
        if (router) {
            router->retireSocket(socket);
        } else {
            socket->deleteLater();
        }
    };
    QObject::connect(socket, &QLocalSocket::disconnected, socket, retire);
    // A client that stopped reading would hold the socket open: the bound
    // drops what it has not taken. The abort may emit disconnected, which
    // retires the socket too: a second deleteLater() and a second insert
    // into m_socketsToDelete change nothing.
    QTimer::singleShot(std::max(0, flushTimeoutMs), socket, [socket, retire]() {
        socket->abort();
        retire();
    });
    // Writes all that the client can take now, so a program whose event
    // loop has ended delivers it too. One turn of the event loop writes one
    // block only.
    socket->flush();
    // Closes at once (with disconnected) when nothing waits, and otherwise
    // once the write buffer has drained.
    socket->disconnectFromServer();
}

void IpcRouter::closeWithMalformedDiagnostic(QLocalSocket* socket, const QString& message)
{
    if (!socket) {
        return;
    }
    socket->write(writeLine(buildError(0, QString::fromUtf8(ErrorCode::MalformedRequest), message)));
    // waitForBytesWritten gives the diagnostic frame a chance to land
    // in the kernel send buffer before abort() resets the socket;
    // abort() discards any pending writes by design.
    socket->waitForBytesWritten(100);
    socket->abort();
}

void IpcRouter::dispatch(QLocalSocket* socket, const QByteArray& line)
{
    QString parseError;
    qint64 requestId = 0;
    const auto reqOpt = parseRequest(line, &parseError, &requestId);
    if (!reqOpt) {
        // With the id of the line when it has a valid one, so that the
        // client can give the error to the request that it answers.
        const QJsonObject err = buildError(requestId, QString::fromUtf8(ErrorCode::MalformedRequest), parseError);
        socket->write(writeLine(err));
        // Increment per-socket malformed-frame counter. If the peer
        // keeps streaming garbage past detail::MaxConsecutiveMalformedFrames
        // in a row, close the connection so the router doesn't keep
        // echoing errors indefinitely.
        int& count = m_malformedCountBySocket[socket];
        if (++count > detail::MaxConsecutiveMalformedFrames) {
            qWarning("PhosphorIpc::IpcRouter::dispatch: socket exceeded %d consecutive malformed frames; closing",
                     detail::MaxConsecutiveMalformedFrames);
            // No additional diagnostic frame here — the per-frame
            // MALFORMED_REQUEST written via socket->write above
            // already told the peer; we only need to flush + abort.
            socket->waitForBytesWritten(100);
            socket->abort();
        }
        return;
    }
    // A well-formed frame clears the malformed counter; we only
    // close on CONSECUTIVE garbage, not on a one-off bad line in
    // an otherwise-healthy stream.
    m_malformedCountBySocket.remove(socket);
    const Request& req = *reqOpt;

    if (req.type == QLatin1String(RequestType::List)) {
        QJsonArray arr;
        for (const QString& name : listTargets()) {
            arr.append(name);
        }
        socket->write(writeLine(buildReply(req.id, arr)));
        return;
    }
    if (req.type == QLatin1String(RequestType::Schema)) {
        QObject* obj = target(req.target);
        if (!obj) {
            socket->write(writeLine(buildError(req.id, QString::fromUtf8(ErrorCode::NoSuchTarget),
                                               QStringLiteral("unknown target '%1'").arg(req.target))));
            return;
        }
        socket->write(writeLine(buildReply(req.id, schemaFor(req.target))));
        return;
    }
    if (req.type == QLatin1String(RequestType::Call)) {
        runCall(socket, req, CallRequest{.id = req.id, .noReply = req.noReply});
        return;
    }
    if (req.type == QLatin1String(RequestType::Subscribe)) {
        handleSubscribe(socket, req);
        return;
    }
    if (req.type == QLatin1String(RequestType::Unsubscribe)) {
        handleUnsubscribe(socket, req.id, req.subscriptionId);
        return;
    }
    socket->write(writeLine(buildError(req.id, QString::fromUtf8(ErrorCode::MalformedRequest),
                                       QStringLiteral("unknown request type '%1'").arg(req.type))));
}

void IpcRouter::runCall(QLocalSocket* socket, const Request& req, const CallRequest& request)
{
    // readFrames dispatches only for an open socket, and the router knows
    // the id of every one.
    const Connection connection = m_connectionBySocket.value(socket);
    Q_ASSERT(connection.id != 0);
    InvokeOutcome outcome = InvokeOutcome::Ok;
    CallError error;
    const QVariant result = invokeCall(req.target, req.fn, req.args, connection, request, &outcome, &error);
    // The call ran, or failed, and its client does not want to know. Or the
    // method closed the connection (stop(), or sendEvent past the output
    // limit), and its answer has nowhere to go.
    if (request.noReply || socket->state() != QLocalSocket::ConnectedState) {
        return;
    }
    if (outcome == InvokeOutcome::Deferred) {
        if (connection.id == 0) {
            // A deferral needs the connection's id, and without one the
            // pending reply held no call: nothing would answer.
            socket->write(writeLine(buildError(request.id, QString::fromUtf8(ErrorCode::CallAbandoned),
                                               QStringLiteral("the call came from an unknown connection"))));
        }
        // Otherwise the pending reply answers the call later, or did
        // already.
        return;
    }
    if (outcome != InvokeOutcome::Ok) {
        socket->write(writeLine(buildError(request.id, error.code, error.message, error.detail)));
        return;
    }
    sendResult(socket, req.target, request, variantToJson(result));
}

bool IpcRouter::sendResult(QLocalSocket* socket, const QString& targetName, const CallRequest& request,
                           const QJsonValue& result)
{
    if (!request.signalName.isEmpty()) {
        // Again: the query can have run an event loop, or answers only now.
        std::optional<CallError> error = subscriptionError(socket, request.id, targetName, request.signalName);
        if (!error && target(targetName) != request.object) {
            error = CallError{QString::fromUtf8(ErrorCode::NoSuchTarget),
                              QStringLiteral("target '%1' went away before its query answered").arg(targetName),
                              {}};
        }
        if (error) {
            socket->write(writeLine(buildError(request.id, error->code, error->message, error->detail)));
            return false;
        }
        addSubscription(socket, request.id, targetName, request.signalName);
    }
    socket->write(writeLine(buildReply(request.id, result)));
    return true;
}

IpcPendingReply IpcRouter::deferCall(IpcCallContext::Call& call)
{
    Q_ASSERT(thread() == QThread::currentThread());
    // The connection may have closed during the method already (stop(),
    // sendEvent past the output limit). Its calls were taken out of the
    // books then, and an entry made now would stay until the target drops
    // the pending reply. The pending reply holds the call all the same,
    // and finds nothing to answer.
    if (!connectedSocket(call.connectionId)) {
        call.pendingToken = ++m_lastPendingToken;
        return IpcPendingReply(this, call.pendingToken, *call.info);
    }
    QSet<quint64>& tokens = m_pendingTokensByConnection[call.connectionId];
    if (tokens.size() >= MaxPendingCallsPerConnection) {
        // An error the method sent already is the more telling one.
        if (!call.failed) {
            call.failed = true;
            call.failedByRouter = true;
            call.message = QStringLiteral("too many deferred calls waiting on this connection (cap %1)")
                               .arg(MaxPendingCallsPerConnection);
        }
        return IpcPendingReply(this, *call.info);
    }
    const quint64 token = ++m_lastPendingToken;
    m_pendingCalls.insert(
        token, PendingCall{*call.info, CallRequest{call.requestId, call.noReply, call.signalName, call.signalObject}});
    tokens.insert(token);
    call.pendingToken = token;
    return IpcPendingReply(this, token, *call.info);
}

std::optional<IpcRouter::PendingCall> IpcRouter::takePendingCall(quint64 token)
{
    const auto it = m_pendingCalls.constFind(token);
    if (it == m_pendingCalls.cend()) {
        return std::nullopt;
    }
    const PendingCall pending = it.value();
    m_pendingCalls.erase(it);
    const auto tokens = m_pendingTokensByConnection.find(pending.info.connectionId);
    if (tokens != m_pendingTokensByConnection.end()) {
        tokens->remove(token);
        if (tokens->isEmpty()) {
            m_pendingTokensByConnection.erase(tokens);
        }
    }
    return pending;
}

bool IpcRouter::finishPendingCall(quint64 token, const QJsonValue& result)
{
    Q_ASSERT(thread() == QThread::currentThread());
    const std::optional<PendingCall> pending = takePendingCall(token);
    QLocalSocket* socket = pending ? socketForAnswer(*pending) : nullptr;
    if (!socket) {
        return false;
    }
    // As in invokeCall, an answer without a result has nothing to hide.
    const std::optional<CallError> refusal =
        result.isNull() || result.isUndefined() ? std::nullopt : refusedAnswer(pending->info, pending->toldReduced);
    if (refusal) {
        socket->write(writeLine(buildError(pending->request.id, refusal->code, refusal->message, refusal->detail)));
        return false;
    }
    return sendResult(socket, pending->info.target, pending->request, result);
}

bool IpcRouter::isReducedNow(const IpcCallInfo& info) const
{
    return checkAccess(info).kind != IpcAccess::Kind::Allow;
}

void IpcRouter::noteToldReduced(quint64 token, bool reduced)
{
    const auto it = m_pendingCalls.find(token);
    if (it != m_pendingCalls.end()) {
        it->toldReduced = reduced;
    }
}

void IpcRouter::forgetReducedPendingCalls()
{
    for (auto it = m_pendingCalls.begin(); it != m_pendingCalls.end(); ++it) {
        if (it->toldReduced && !isReducedNow(it->info)) {
            it->toldReduced = false;
        }
    }
}

std::optional<IpcRouter::CallError> IpcRouter::refusedAnswer(const IpcCallInfo& info, bool toldReduced) const
{
    const IpcAccess access = checkAccess(info);
    if (access.kind == IpcAccess::Kind::Deny) {
        return deniedError(info, access);
    }
    // The target did not ask, or it built its answer for a call that was not
    // reduced then. The answer can hold private fields.
    if (access.kind == IpcAccess::Kind::Reduce && !toldReduced) {
        return CallError{QString::fromUtf8(ErrorCode::SessionLocked),
                         QStringLiteral("the session is locked, and '%1.%2' did not reduce its answer")
                             .arg(info.target, info.function),
                         {}};
    }
    return std::nullopt;
}

void IpcRouter::abandonPendingCall(quint64 token)
{
    Q_ASSERT(thread() == QThread::currentThread());
    const std::optional<PendingCall> pending = takePendingCall(token);
    if (QLocalSocket* socket = pending ? socketForAnswer(*pending) : nullptr) {
        socket->write(writeLine(buildError(pending->request.id, QString::fromUtf8(ErrorCode::CallAbandoned),
                                           QStringLiteral("the target dropped the call without answering it"))));
    }
}

bool IpcRouter::failPendingCall(quint64 token, const QString& code, const QString& message, const QJsonObject& detail)
{
    Q_ASSERT(thread() == QThread::currentThread());
    const std::optional<PendingCall> pending = takePendingCall(token);
    QLocalSocket* socket = pending ? socketForAnswer(*pending) : nullptr;
    if (!socket) {
        return false;
    }
    // The text and the detail of the target's error are an answer too.
    if (const std::optional<CallError> refusal = refusedAnswer(pending->info, pending->toldReduced)) {
        socket->write(writeLine(buildError(pending->request.id, refusal->code, refusal->message, refusal->detail)));
        return false;
    }
    socket->write(writeLine(buildError(pending->request.id, code, message, detail)));
    return true;
}

QLocalSocket* IpcRouter::connectedSocket(quint64 connectionId) const
{
    QLocalSocket* socket = m_socketByConnectionId.value(connectionId).data();
    return socket && socket->state() == QLocalSocket::ConnectedState ? socket : nullptr;
}

void IpcRouter::flushConnection(quint64 connectionId)
{
    if (QLocalSocket* const socket = connectedSocket(connectionId)) {
        socket->flush();
    }
}

QLocalSocket* IpcRouter::socketForAnswer(const PendingCall& pending) const
{
    return pending.request.noReply ? nullptr : connectedSocket(pending.info.connectionId);
}

void IpcRouter::connectionGone(quint64 connectionId)
{
    // connectionClosed goes out from the event loop. A close happens
    // inside router calls (the abort in sendEvent or broadcastEvent when a
    // client is too far behind, stop()), and a slot that ends the
    // connection's work must not run inside the target code that made
    // that call. One queued flush serves every close
    // booked before it runs.
    m_closedConnections.append(connectionId);
    if (m_closedConnections.size() == 1) {
        QMetaObject::invokeMethod(this, &IpcRouter::announceClosedConnections, Qt::QueuedConnection);
    }
}

void IpcRouter::announceClosedConnections()
{
    // takeFirst, not a range loop: a slot may close another connection,
    // which appends to the list while it is being sent. A slot that
    // destroys the router (against the IpcRouter.h lifetime rule, but
    // cheap to survive) ends the loop.
    const QPointer<IpcRouter> self(this);
    while (self && !m_closedConnections.isEmpty()) {
        Q_EMIT connectionClosed(m_closedConnections.takeFirst());
    }
}

} // namespace PhosphorIpc
