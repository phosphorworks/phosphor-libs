// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <PhosphorIpc/IpcAccess.h>
#include <PhosphorIpc/IpcCallContext.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/phosphoripccore_export.h>

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QMetaMethod>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantList>
#include <QtCore/qtclasshelpermacros.h>

#include <memory>
#include <optional>
#include <utility>

QT_BEGIN_NAMESPACE
class QLocalServer;
class QLocalSocket;
QT_END_NAMESPACE

namespace PhosphorIpc {

// Central JSON-over-Unix-socket dispatcher. Owns one QLocalServer and
// the registry of named callable QObject "targets". Speaks the
// NDJSON wire protocol defined in IpcProtocol.h. Single-threaded:
// must be used on the thread that owns it, normally the GUI thread
// (Qt's QLocalServer + the QMetaObject::invokeMethod path both assume
// that).
//
// Connections
//   - Each accepted client connection gets an id, unique in the process
//     and never reused (also across routers). A target reads the id of
//     the connection that runs its call with IpcCallContext::connectionId().
//     The id belongs to the router that runs the call: a target
//     registered on several routers sends its events through the one
//     that accepted the connection, or sendEvent() finds no connection.
//   - The router also reads, at accept, the credentials of the process
//     that connected (SO_PEERCRED). A peer that runs as another user is
//     closed at once, with a warning: it gets no id, and
//     connectionRefused() follows. The socket mode 0600 already keeps
//     other users out; this check is a second defense, for a socket in a
//     directory that others can reach. A target reads the process ID
//     with IpcCallContext::connectionPid().
//   - A call answers when its method returns, unless the method defers
//     its reply (IpcCallContext::deferReply, see IpcPendingReply.h).
//     Replies carry the request id, so a deferred reply may arrive after
//     the replies to later calls on the same connection.
//   - sendEvent() writes an event to one connection. Everything written
//     to a connection (replies, errors, events) arrives in write order.
//   - connectionOpened(id) follows the accept of every connection, and
//     connectionClosed(id) its close. With setMaxConnections, a
//     connection past the cap is closed at accept instead: it gets no
//     id, and connectionRefused() follows.
//   - The router reads one request of a connection at a time. A method
//     that spins a nested event loop holds back every later request of
//     its own connection (calls, subscribes, list) until it returns, so
//     it must not wait there for another request of the same client:
//     defer the reply instead. Other connections are served meanwhile.
//
// Lifetime
//   - Application owns one IpcRouter (typically constructed in main()
//     alongside the QQmlApplicationEngine).
//   - Targets register their backing QObjects via registerTarget;
//     unregisterTarget drops them. Target QObjects must outlive their
//     registration (QPointer tracking handles dangling-pointer paths
//     defensively, but the contract is "drop the registration before
//     destroying the QObject").
//   - Subscribers are tracked per-(target, signal-name, socket)
//     tuple. Socket disconnect auto-prunes the subscriber set.
//     hasSubscribers() tells a target whether an event has anyone to
//     go to, and subscribersChanged() when that answer changes.
//   - Do not destroy the router from inside a call it runs or a signal
//     it emits (a target method, a connectionClosed slot): it is still
//     on the stack. stop() is fine there. So is deleteLater(), except
//     inside a nested event loop that a target method spins: that loop
//     runs the deletion, while the method's call is still on the stack.
//
// Errors
//   - start() returns false on bind failure (path conflict, perms,
//     missing XDG dir). The application logs the reason and
//     continues without IPC; failure is non-fatal.
//   - All wire-level errors are reported back to the client as
//     {"type":"error",...} responses (see PhosphorIpc::ErrorCode).
class PHOSPHORIPCCORE_EXPORT IpcRouter : public QObject
{
    Q_OBJECT
public:
    explicit IpcRouter(QObject* parent = nullptr);
    ~IpcRouter() override;
    Q_DISABLE_COPY_MOVE(IpcRouter)

    // The most deferred calls one connection may have waiting for their
    // answer (IpcCallContext::deferReply). Each holds router state and
    // whatever work its target keeps, so a client that pipelines calls to
    // a deferring method cannot grow them without bound. A call past the
    // cap fails with CALL_FAILED when its method returns. An answer, or
    // the close of the connection, makes room.
    static constexpr int MaxPendingCallsPerConnection = 256;

    // Each app has its own socket, named after the app. An app name is
    // lower-case ASCII letters, digits and '-', and starts with a letter
    // ("example", "phosphor-ipc-demo"). The functions below give nothing
    // for another name. The server and its clients use the same function,
    // so that they agree on the path.

    // $XDG_RUNTIME_DIR/<appName>.sock. Empty when XDG_RUNTIME_DIR is not
    // set.
    [[nodiscard]] static QString defaultSocketPath(const QString& appName);

    // The environment variable that overrides the socket of `appName`: the
    // name in upper case, '-' as '_', and "_SOCKET" after it
    // (EXAMPLE_SOCKET for "example").
    [[nodiscard]] static QString socketEnvironmentVariable(const QString& appName);

    // The value of socketEnvironmentVariable(appName) when it is set and
    // not empty, else defaultSocketPath(appName).
    [[nodiscard]] static QString socketPathForApp(const QString& appName);

    // An app with one instance on each Wayland display, such as the
    // compositor, names its socket after the display too. Every app uses
    // this one rule, so that the suite agrees on it.

    // `waylandDisplay` (WAYLAND_DISPLAY), safe in a file name. A display in
    // `runtimeDirectory` loses that directory first, because Wayland reads
    // a relative display there: both spellings name one display. Then a
    // leading '/' goes, and each byte that is not an ASCII letter, a digit,
    // '-', '_' or '.' becomes '_'. "wayland-0" when nothing is left.
    [[nodiscard]] static QString displayName(const QString& waylandDisplay, const QString& runtimeDirectory = {});

    // $XDG_RUNTIME_DIR/<appName>-<display>.sock, with displayName() of
    // $WAYLAND_DISPLAY. Empty when XDG_RUNTIME_DIR is not an absolute path,
    // or when the path is longer than a socket address takes (107 bytes on
    // Linux).
    [[nodiscard]] static QString displaySocketPath(const QString& appName);

    // The value of socketEnvironmentVariable(appName) when it is set and
    // not empty, else displaySocketPath(appName). A program and its clients
    // use this one, so that a test or a nested session gives them a socket
    // of its own.
    [[nodiscard]] static QString displaySocketPathForApp(const QString& appName);

    // Bind the listening socket at `socketPath`. There is no default
    // path: an app gives its own, usually socketPathForApp(). An empty
    // path makes start() fail. Give an absolute path: a name that does
    // not start with '/' is a file in the temporary directory, as
    // QLocalServer takes it, and other users can write there. The socket
    // file has mode 0600, and the process umask stays as it is (it is
    // one for every thread). A stale socket at the path (one that
    // refuses a connection) is replaced. Anything else there makes
    // start() fail.
    // Returns false on bind failure; safe to retry after stop().
    bool start(const QString& socketPath);

    // Close the listening socket and every client connection, each of
    // which then gets its connectionClosed. Idempotent. A target method
    // may call it: the connection whose call runs is closed too, and the
    // method's return value goes nowhere. What is still unwritten to a
    // connection is dropped: stop() is stop(StopMode::Abort).
    void stop();

    // How stop() ends the client connections.
    enum class StopMode {
        // Close each one at once and drop what is still unwritten to it.
        Abort,
        // Deliver what was written to each one (replies, errors, events)
        // first, then close it.
        Flush,
    };
    // The default bound on the delivery of StopMode::Flush.
    static constexpr int DefaultFlushTimeoutMs = 5000;

    // stop() in `mode`. The router stops listening and forgets every
    // connection at once, as stop() does: connectionClosed follows for
    // each, from the event loop, and sendEvent() and pending replies find
    // them closed. StopMode::Flush writes what each client can take at once
    // before it returns, so a program can call it after its event loop
    // ended. A connection that still has bytes to write closes once the
    // client has taken them, or is aborted when `flushTimeoutMs` pass first
    // (a client that stopped reading). The output limit bounds what is
    // waiting, and the router reads nothing more from the connection
    // meanwhile. That delivery goes on from the event loop and does not
    // need the router: it is fine to destroy the router right after this
    // call. Without an event loop, what a client cannot take at once is lost
    // when the program exits, and the timeout does not run.
    void stop(StopMode mode, int flushTimeoutMs = DefaultFlushTimeoutMs);

    // The socket path that start() bound. Empty if start() has not
    // been called or failed.
    [[nodiscard]] QString socketPath() const;

    // The most client connections open at once. Each holds a descriptor
    // and router state, so a socket that other processes can reach (one
    // forwarded to another host, for example) caps them. A connection
    // accepted while `max` are open is closed at once, before it is read:
    // it gets no id and no connectionOpened or connectionClosed, and
    // connectionRefused() follows. Lowering the cap closes no open
    // connection. 0 (the default) and below: no limit.
    void setMaxConnections(int max);
    [[nodiscard]] int maxConnections() const;
    // The longest request line that the router reads, its newline included.
    // At least 1, and MaxRequestLineBytes (1 MiB) by default. It holds for
    // the open connections too. A client that sends a longer line loses its
    // connection, so give the clients the same limit
    // (IpcClient::setMaxRequestLineBytes). Each connection can take that
    // much memory.
    void setMaxRequestLineBytes(qint64 bytes);
    [[nodiscard]] qint64 maxRequestLineBytes() const;
    // The client connections open now: accepted, and not closed yet.
    [[nodiscard]] int connectionCount() const;

    // Register a target QObject under a name. Returns true if the
    // registry now binds `name` to `object` (a fresh registration,
    // OR an idempotent re-register of the same object under the same
    // name — silent success, no warning). Returns false when the
    // call is rejected (empty name, null object, or a different
    // object already owns the name; the latter emits a qWarning).
    // Marked nodiscard because callers that must pair register with
    // unregister (e.g. IpcTarget's componentComplete/destructor
    // pairing) NEED the result to know whether the registration is
    // theirs to undo.
    [[nodiscard]] bool registerTarget(const QString& name, QObject* object);
    // Unregister the entry under `name` only if it currently binds
    // to `object`. Mismatched calls are silently ignored so a target
    // whose registration was rejected (duplicate name) cannot
    // accidentally tear down the legitimate owner's binding on
    // destruction. Pass nullptr to drop the entry unconditionally
    // (administrative use, e.g. the shell's shutdown path).
    // The subscriptions to the target end with it: each subscriber gets
    // {"type":"error","id":<subscriptionId>,"code":"NO_SUCH_TARGET",...}.
    void unregisterTarget(const QString& name, QObject* object = nullptr);

    // Sets the function table of the target `target`: what the router and
    // its users know about each function beside its signature. It replaces
    // the whole table, and an empty list removes it. The table belongs to
    // the name, so it can come before registerTarget(), and it stays after
    // unregisterTarget(). A second entry for a name is ignored with a
    // warning. A call that already runs, or waits for its deferred answer,
    // keeps the class that it started with.
    //
    // With `object`, the table belongs to that target: it goes away when the
    // object is unregistered or destroyed, so a later target of the name
    // does not get its classes. The call does nothing when `object` is not
    // the registered target. It also does nothing, with a warning, when the
    // name has a table without an object: the application set those classes,
    // and a target cannot loosen them. IpcTarget.functions of a QML target
    // works so.
    void setFunctionInfo(const QString& target, const QList<IpcFunctionInfo>& functions,
                         const QObject* object = nullptr);

    // The function table of `target`, sorted by name. Empty without a table.
    [[nodiscard]] QList<IpcFunctionInfo> functionInfo(const QString& target) const;

    // Sets what the schema tells about each event of the target. The rules
    // of setFunctionInfo() for the name and for `object` apply.
    void setEventInfo(const QString& target, const QList<IpcEventInfo>& events, const QObject* object = nullptr);
    // The event table of `target`, sorted by name. Empty without a table.
    [[nodiscard]] QList<IpcEventInfo> eventInfo(const QString& target) const;

    // Every function of the registered targets that has no lock class, as
    // "target.function", sorted. An application's test compares it with an
    // empty list, because an access check refuses such a function while the
    // session is locked.
    [[nodiscard]] QStringList functionsWithoutClass() const;

    // Every function, argument and event of the registered targets that has
    // no description, sorted: "target.function", "target.function(argument)",
    // "target.event" and "target.event(argument)". An argument without a
    // name shows as its position, from 1. An application's test compares it
    // with an empty list. The signal of a property that has no parameter is
    // not in the list, because QML makes one for each property. A target
    // that sends it as an event gives it an entry in the event table.
    [[nodiscard]] QStringList withoutDescription() const;

    // Sets the check that decides whether a call runs. The router asks it
    // for each call of a function that exists, before it converts the
    // arguments, for C++ and QML targets, and also for a direct invoke().
    // It asks again when a call answers with a result or an error, now or
    // deferred, because the session can have been locked since the call
    // started. A function that locks the session and returns a value
    // therefore needs a class that the check allows. An answer without a
    // result has nothing to hide, and goes out unchecked. No target checks the
    // access itself: see IpcAccess for the decisions, and isReduced() of
    // IpcCallContext and IpcPendingReply for a reduced call.
    //
    // An answer of a reduced call goes out only when its target asked
    // isReduced() and was last told true, and the router did not forget that
    // since (see IpcCallContext::isReduced). In all other cases the client
    // gets SESSION_LOCKED. This includes an error that the target sends
    // before it asks, because its text and its detail can be private.
    //
    // The check does not cover events. A target that sends an event with
    // private content needs the lock state from the application (see
    // broadcastEvent and sendEvent).
    //
    // The check runs inside router calls. It must return at once. It must
    // not throw, run an event loop, call the router or delete a target. A
    // router without a check warns one time when a client calls a function
    // that has a class. An application with more than one router sets it
    // on each of them. An empty check, the default, allows each call.
    void setAccessCheck(IpcAccessCheck check);
    // Whether a check is set, for the test of an application that needs one.
    [[nodiscard]] bool hasAccessCheck() const;

    [[nodiscard]] QStringList listTargets() const;

    // Look up the live QObject backing a target. Returns nullptr if
    // the target is unknown or its backing QObject was destroyed
    // out from under us (QPointer auto-clears).
    [[nodiscard]] QObject* target(const QString& name) const;

    // Generate the JSON Schema for one target. Walks the target
    // QObject's metaobject, and adds what the function table and the event
    // table say; see IpcSchemaGenerator.h for the
    // QMetaType → JSON Schema mapping. For unknown targets, returns
    // the empty-shaped document `{target: "<name>", functions: [],
    // signals: []}` (matches `IpcSchemaGenerator::schemaFor(name,
    // nullptr)`). The wire dispatcher still replies with a
    // NO_SUCH_TARGET error frame for `schema` requests on unknown
    // targets; this convenience accessor returns the same shape a
    // schema-generator caller would see directly.
    [[nodiscard]] QJsonObject schemaFor(const QString& target) const;

    // Structured outcome of an invoke() call. The wire dispatcher
    // maps these onto PhosphorIpc::ErrorCode strings without
    // string-matching the human-readable message.
    enum class InvokeOutcome {
        Ok,
        NoSuchTarget,
        NoSuchFn,
        ArgCountMismatch,
        ArgConvertFailed,
        InvokeFailed,
        // The method ran and failed through IpcCallContext::sendErrorReply.
        // The error message is the target's.
        CallFailed,
        // The method deferred its reply (IpcCallContext::deferReply). On
        // a direct invoke() there is no client to answer later: the return
        // value is dropped and the pending reply holds no call.
        Deferred,
        // The access check refused the call. The method did not run, or the
        // router dropped its answer (see setAccessCheck). The error message
        // is the check's or the router's.
        Denied,
    };

    // Synchronously invoke target.fn(args). Returns the function's
    // return value as a QVariant; on failure returns an invalid
    // QVariant and populates the optional outcome / message
    // out-params. Pass nullptr if the caller doesn't need them.
    // A target that inherits IpcCallContext runs the method as a wire
    // call, and can fail it with sendErrorReply (CallFailed). The call
    // comes from no connection: IpcCallContext::connectionId() and
    // connectionPid() are 0. A value of a type with a registered converter
    // (registerVariantConverter) comes back as what the converter gives. A
    // JavaScript object of an untyped QML function is thus a QVariantMap. This includes the entries of a
    // QVariantList, a QVariantMap and a QVariantHash. A JavaScript value in
    // another container comes back as it is, and its getters then run
    // outside the call, where isReduced() is false.
    QVariant invoke(const QString& target, const QString& fn, const QVariantList& args,
                    InvokeOutcome* outcome = nullptr, QString* errorMessage = nullptr);

    // Broadcast a JSON event to every connected subscriber that has
    // subscribed to (target, signalName). The IpcTarget QML type's
    // emitEvent() method is the canonical call site, plugin
    // authors call emitEvent("countChanged", [value]) whenever a
    // wire-visible state transition happens, which is more explicit
    // than auto-introspecting QObject signals. Called off the router's
    // thread it sends nothing (with a warning; debug builds assert).
    //
    // The access check does not cover events, so the target keeps private
    // content out of them. An event belongs to no call: the target takes the
    // lock state from the application, and not from isReduced(), which is
    // false outside a call. A target that left something out sends its state
    // again after the unlock.
    void broadcastEvent(const QString& target, const QString& signalName, const QJsonArray& args);

    // Whether a client connection subscribes to (target, signalName) now:
    // whether broadcastEvent(target, signalName, ...) has anyone to write
    // to. A target that builds its events at some cost (merges them, runs
    // a timer for them) asks before it does, and skips the work while the
    // answer is false. A subscription counts from the subscribe that the
    // router accepted until its unsubscribe, the close of its connection
    // (once the router has seen it), the end of the target's subscriptions
    // (unregisterTarget, or the destruction of the target object) or
    // stop(). The router keeps a count for each (target, signal), so the
    // call costs one hash lookup, whatever the number of connections.
    [[nodiscard]] bool hasSubscribers(const QString& target, const QString& signalName) const;

    // Write one event to the client connection `connectionId`, whether
    // or not it subscribed to anything:
    //   {"type":"event","target":<target>,"signal":<signalName>,"args":[...]}
    // The frame names the event in place of a subscriptionId, which it
    // has none of. It is meant for a call's own output, sent to the
    // client that made the call: take the id from
    // IpcCallContext::connectionId() while the call runs. Declare the
    // event as a signal on the target, as for broadcast events, so the
    // schema lists it. The schema then also offers the signal for
    // subscription, and a subscriber gets only what broadcastEvent sends
    // under that name: a target that wants both kinds of listener calls
    // both. The event goes out after everything written to the
    // connection before it, and before what is written after it, such as
    // the reply of IpcPendingReply::finish().
    //
    // Returns true when the event was queued on an open connection. A
    // client that went away before the router noticed loses it, and
    // connectionClosed follows. Returns false, and writes nothing, for an
    // empty target or signal name, for an id that names no open
    // connection of this router (unknown, or closed already), and when
    // called off the router's thread (with a warning; debug builds
    // assert). The same output limit applies as for broadcastEvent: a
    // connection more than 16 MiB behind is closed (with a warning) and
    // the call returns false.
    //
    // The access check does not cover events, also not the output of a
    // call. A method asks IpcCallContext::isReduced() before it sends
    // private content. A deferred job asks IpcPendingReply::isReduced()
    // before each event, because the session can have been locked since the
    // last one.
    bool sendEvent(quint64 connectionId, const QString& target, const QString& signalName, const QJsonArray& args);
    // sendEvent(), which also sets `*lineBytes` (when not null) to the
    // size of the line it wrote, its '\n' included: the bytes the client
    // reads for this event, for a target that counts what its client has
    // taken. 0 when it returns false.
    bool sendEvent(quint64 connectionId, const QString& target, const QString& signalName, const QJsonArray& args,
                   qint64* lineBytes);

Q_SIGNALS:
    void targetRegistered(const QString& name);
    void targetUnregistered(const QString& name);
    // The router accepted the client connection `connectionId`, the id
    // that IpcCallContext::connectionId() and connectionClosed() name
    // later. Sent from the event loop, when the router accepts, before it
    // reads anything the client sent. sendEvent() to the id works from
    // the slot on.
    void connectionOpened(quint64 connectionId);
    // The router closed a connection at accept, because maxConnections()
    // were open or because the peer runs as another user. Sent once per
    // refused connection, from the event loop.
    void connectionRefused();
    // The client connection `connectionId` has closed: the client went
    // away, the router closed it (malformed input, output limit) or
    // stop() ran. Sent once per connection, from the event loop and
    // never synchronously from inside a call into the router (such as
    // sendEvent or stop), so a slot may end the connection's work and
    // destroy its pending replies right there. A target method that
    // spins a nested event loop can get it inside that loop, as it can
    // any queued signal. By then sendEvent() to the id returns false and
    // pending replies for it drop their answer.
    //
    // The router's destructor sends it, for the connections it closes,
    // before it returns. A receiver that holds the router as a member and
    // connects this to its own slot is then partly destroyed: members
    // declared after the router are gone. Declare the router after the
    // state the slot uses, or disconnect before the router goes.
    void connectionClosed(quint64 connectionId);
    // hasSubscribers(target, signalName) changed: the first subscriber to
    // the pair came, or the last one went. A target starts or stops the
    // work that builds the pair's events here. Sent from the event loop,
    // as connectionClosed is, and never synchronously from inside a call
    // into the router (unregisterTarget, stop(), or the close of a
    // connection in broadcastEvent or sendEvent). Sent only when the
    // answer differs from the one the previous subscribersChanged of the
    // pair told (none: false), so a subscriber that comes and goes before
    // the event loop runs sends nothing. Read the answer with
    // hasSubscribers(). The router's destructor sends none.
    void subscribersChanged(const QString& target, const QString& signalName);

private:
    friend class IpcCallContext;
    friend class IpcPendingReply;
    friend class SingleInstanceSocket;

    // How the client made a call: the id for the answer, and whether it
    // wants none. For the query of a subscribe also the signal that the
    // answer subscribes to, and the target object that it belongs to.
    struct CallRequest
    {
        qint64 id = 0;
        bool noReply = false;
        QString signalName = {};
        QPointer<QObject> object = {};
    };

    // A deferred call waiting for its answer: where the answer goes, and
    // what the access check needs to decide about it again.
    struct PendingCall
    {
        IpcCallInfo info;
        CallRequest request;
        // Whether the target asked the pending reply and was told that the
        // call is reduced, and nobody was told otherwise since.
        bool toldReduced = false;
    };

    // An open connection: its id, and the process ID of the client that
    // connected (0 where the router could not read it).
    struct Connection
    {
        quint64 id = 0;
        qint64 pid = 0;
    };

    // Why a call failed, as its error frame tells it.
    struct CallError
    {
        QString code;
        QString message;
        QJsonObject detail;
    };

    // invoke() for the call `request` from `connection` (an id of 0:
    // none), as the wire dispatcher makes it. Sets
    // `*error` for each outcome but Ok and Deferred.
    QVariant invokeCall(const QString& target, const QString& fn, const QVariantList& args,
                        const Connection& connection, const CallRequest& request, InvokeOutcome* outcome,
                        CallError* error);
    // Registers the running call's pending reply. Called by
    // IpcCallContext::deferReply for a call from a connection. Past
    // MaxPendingCallsPerConnection it fails the call instead and returns a
    // pending reply that holds no call.
    IpcPendingReply deferCall(IpcCallContext::Call& call);
    // Answer a pending call once: the first answer takes the call out of
    // m_pendingCalls, and later ones find nothing. True when the answer
    // was queued on an open connection.
    bool finishPendingCall(quint64 token, const QJsonValue& result);
    bool failPendingCall(quint64 token, const QString& code, const QString& message, const QJsonObject& detail);
    // Whether the check reduces or refuses the call now.
    [[nodiscard]] bool isReducedNow(const IpcCallInfo& info) const;
    // Notes what isReduced() told the target about the pending call
    // `token`, when there is one.
    void noteToldReduced(quint64 token, bool reduced);
    // Clears "told reduced" of each pending call that is not reduced now.
    void forgetReducedPendingCalls();
    // Asks the check before a result or an error of the target goes out. The
    // error that goes out in place of it: the check refuses the call by now,
    // or it reduces the call, and the target never asked or was last told
    // that the call is not reduced.
    [[nodiscard]] std::optional<CallError> refusedAnswer(const IpcCallInfo& info, bool toldReduced) const;
    // Answers a call that its target dropped with CALL_ABANDONED.
    void abandonPendingCall(quint64 token);
    // The decision of the access check about a call. Allow without a check.
    [[nodiscard]] IpcAccess checkAccess(const IpcCallInfo& info) const;
    // Removes the tables that the target `name` gave with its object.
    void dropTablesOfObject(const QString& name);
    // The class of a function in the function tables.
    [[nodiscard]] std::optional<IpcLockClass> lockClassOf(const QString& target, const QString& fn) const;
    // The error of a call that the check refused.
    static CallError deniedError(const IpcCallInfo& info, const IpcAccess& access);
    // Takes the pending call `token` out of the books, or nothing when no
    // call waits under it.
    std::optional<PendingCall> takePendingCall(quint64 token);
    // The open connection with this id, or nullptr.
    [[nodiscard]] QLocalSocket* connectedSocket(quint64 connectionId) const;
    // Writes what waits for the connection now, and not from the event loop.
    void flushConnection(quint64 connectionId);
    // connectedSocket() for the answer of a pending call. nullptr for a call that
    // wants no answer.
    [[nodiscard]] QLocalSocket* socketForAnswer(const PendingCall& pending) const;
    // Book a closed connection for connectionClosed, which the event loop
    // (or the destructor) sends in announceClosedConnections.
    void connectionGone(quint64 connectionId);
    void announceClosedConnections();

    struct CachedMethod
    {
        QByteArray name;
        int methodIndex = -1;
        int parameterCount = 0;
    };

    struct TargetEntry
    {
        QPointer<QObject> object;
        const QMetaObject* cachedMeta = nullptr;
        int cachedMethodCount = 0;
        QList<CachedMethod> methods;
        QList<QByteArray> signals_;
    };

    static void ensureTargetCache(TargetEntry& entry, const QObject* obj);
    static QMetaMethod findCachedMethod(const TargetEntry& entry, const QMetaObject* meta, const QString& fnName,
                                        int expectedArity);
    static bool hasCachedSignal(const TargetEntry& entry, const QString& signalName);

    // Internal subscription record: (subscriptionId, target,
    // signalName), kept per socket in m_subscriptionsBySocket. Events
    // arrive via broadcastEvent() rather than auto-introspected Qt
    // signal connections (which clashed with Q_OBJECT moc-generated
    // qt_metacall, see the explicit-broadcast rationale in
    // IpcTarget::emitEvent).
    struct Subscription
    {
        qint64 subscriptionId = 0;
        QString target;
        QString signalName;
    };
    // (target, signalName): the key of the subscriber counts.
    using SubscriberKey = std::pair<QString, QString>;

    // Count a subscription that was added to, or is being taken out of,
    // m_subscriptionsBySocket. Every path that changes the lists calls
    // one of them, so the counts match the lists. They book the pairs
    // whose answer of hasSubscribers changed for announceSubscribers, and
    // emit nothing themselves: they run inside router calls and inside
    // loops over the lists.
    void countSubscription(const Subscription& subscription);
    void uncountSubscription(const Subscription& subscription);
    // uncountSubscription for every subscription, for stop().
    void uncountAllSubscriptions();
    void bookSubscribersChange(const SubscriberKey& key);
    // Sends subscribersChanged, from the event loop, for each booked pair
    // whose answer differs from the one it told last.
    void announceSubscribers();

    void handleNewConnection();
    // Runs readFrames for `socket`, unless a dispatch on it is on the
    // stack already (a target method spinning a nested event loop), and
    // deletes the socket afterwards when it closed meanwhile.
    void handleClientReadyRead(QLocalSocket* socket);
    void readFrames(QLocalSocket* socket);
    // Handles what `socket` holds, from the event loop.
    void readLater(QLocalSocket* socket);
    void handleClientDisconnected(QLocalSocket* socket);
    // Deletes a closed socket from the event loop, once no dispatch on
    // it is on the stack.
    void retireSocket(QLocalSocket* socket);
    // stop(StopMode::Flush) for one open socket, whose router handlers
    // are gone: closes it once its write buffer has drained, or aborts it
    // after `flushTimeoutMs`, and then deletes it.
    void flushAndClose(QLocalSocket* socket, int flushTimeoutMs);
    // Ends every subscription to the target `name`: each subscriber gets
    // a NO_SUCH_TARGET error under its subscription id.
    void endSubscriptionsTo(const QString& name);
    void dispatch(QLocalSocket* socket, const QByteArray& line);
    // Runs the call of `req`, or the query of a subscribe, and answers it.
    void runCall(QLocalSocket* socket, const Request& req, const CallRequest& request);
    // Sends the result of a call. For the query of a subscribe it adds the
    // subscription first, and nothing runs between the two. False when the
    // client gets an error instead.
    bool sendResult(QLocalSocket* socket, const QString& targetName, const CallRequest& request,
                    const QJsonValue& result);
    void handleSubscribe(QLocalSocket* socket, const Request& req);
    // Why the connection cannot subscribe to the signal under this id, or
    // nothing.
    std::optional<CallError> subscriptionError(QLocalSocket* socket, qint64 id, const QString& targetName,
                                               const QString& signalName);
    void addSubscription(QLocalSocket* socket, qint64 id, const QString& targetName, const QString& signalName);
    void handleUnsubscribe(QLocalSocket* socket, qint64 id, qint64 subscriptionId);
    // Ends the subscribe with this id whose query deferred its reply. False
    // when there is none.
    bool cancelPendingQuery(QLocalSocket* socket, qint64 subscriptionId);
    // Emit a MALFORMED_REQUEST diagnostic to `socket`, give the
    // bytes a brief window to land in the kernel send buffer, then
    // abort() the connection. Shared by the read-side oversize-line
    // and malformed-frame-cap paths so they stay in lockstep if the
    // close protocol ever changes (e.g. switching from abort() to
    // disconnectFromServer()).
    void closeWithMalformedDiagnostic(QLocalSocket* socket, const QString& message);

    std::unique_ptr<QLocalServer> m_server;
    QString m_socketPath;
    // The socket file that start() made, and its identity, so that stop()
    // removes that file and not one that took the path since.
    QByteArray m_socketFile;
    quint64 m_socketDevice = 0;
    quint64 m_socketInode = 0;
    QHash<QString, TargetEntry> m_targets;
    // The function and event tables by target name, and then by the name of
    // the function or event. A table is there with or without a registered
    // target of its name.
    template<typename Info>
    struct InfoTable
    {
        QHash<QString, Info> entries;
        // The table goes away with the registered target.
        bool ofObject = false;
    };
    template<typename Info>
    using InfoTables = QHash<QString, InfoTable<Info>>;
    // setFunctionInfo() and setEventInfo(), which `caller` names.
    template<typename Info>
    void setInfo(InfoTables<Info>& tables, const char* caller, const QString& target, const QList<Info>& entries,
                 const QObject* object);
    InfoTables<IpcFunctionInfo> m_functionInfo;
    InfoTables<IpcEventInfo> m_eventInfo;
    IpcAccessCheck m_accessCheck;
    // The warning about a function table without a check came.
    bool m_warnedWithoutCheck = false;
    // Per-socket subscription list; lets disconnect cleanup walk one
    // socket's subscriptions without scanning the whole router.
    QHash<QLocalSocket*, QList<Subscription>> m_subscriptionsBySocket;
    // The subscriptions to each (target, signal) across every socket: an
    // entry while the count is above 0. hasSubscribers reads it.
    QHash<SubscriberKey, int> m_subscriberCounts;
    // The pairs that subscribersChanged last told had subscribers, and the
    // pairs whose answer changed since announceSubscribers last ran.
    QSet<SubscriberKey> m_announcedSubscribed;
    QSet<SubscriberKey> m_subscribersToAnnounce;
    // Per-socket consecutive malformed-frame counter. Reset to zero
    // on a successfully-parsed frame; closes the connection when the
    // count exceeds detail::MaxConsecutiveMalformedFrames so a peer can't
    // pin the router on parse failures indefinitely.
    QHash<QLocalSocket*, int> m_malformedCountBySocket;
    // The id of every open connection, both ways, and the process that
    // connected. An entry goes when the connection closes, so a lookup by
    // id finds only open connections.
    QHash<QLocalSocket*, Connection> m_connectionBySocket;
    QHash<quint64, QPointer<QLocalSocket>> m_socketByConnectionId;
    // setMaxConnections; 0: no limit.
    int m_maxConnections = 0;
    qint64 m_maxRequestLineBytes = MaxRequestLineBytes;
    // Deferred calls that wait for their answer, by pending-reply token,
    // and the tokens of each connection's calls. A connection's entries go
    // when it closes.
    QHash<quint64, PendingCall> m_pendingCalls;
    QHash<quint64, QSet<quint64>> m_pendingTokensByConnection;
    quint64 m_lastPendingToken = 0;
    // Sockets with a dispatch on the stack, and those of them that closed
    // meanwhile and are deleted when it unwinds. Deleting one earlier
    // frees it under the dispatch (and under Qt's readyRead emission).
    QList<QLocalSocket*> m_socketsInDispatch;
    QList<QLocalSocket*> m_socketsToDelete;
    // Closed connections that connectionClosed has not been sent for yet.
    QList<quint64> m_closedConnections;
};

} // namespace PhosphorIpc
