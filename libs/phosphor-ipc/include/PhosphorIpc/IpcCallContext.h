// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <PhosphorIpc/IpcAccess.h>
#include <PhosphorIpc/IpcPendingReply.h>
#include <PhosphorIpc/phosphoripccore_export.h>

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>

namespace PhosphorIpc {

class IpcRouter;

// Lets a target fail the wire call that runs it, the way QDBusContext
// lets a D-Bus adaptor send an error reply. A target class inherits it
// next to QObject:
//
//     class Control : public QObject, protected PhosphorIpc::IpcCallContext
//     {
//         Q_OBJECT
//     public:
//         Q_INVOKABLE int focus(int pane)
//         {
//             if (!exists(pane)) {
//                 sendErrorReply(QStringLiteral("no pane %1").arg(pane));
//                 return 0;
//             }
//             ...
//         }
//     };
//
// The client then gets {"type":"error","code":"CALL_FAILED","message":...}
// in place of the reply, and the method's return value is dropped. With a
// code, as in sendErrorReply(QString::fromUtf8(ErrorCode::NoWindow), ...),
// the client can tell the failure apart from others.
// IpcRouter::invoke reports InvokeOutcome::CallFailed with the message.
//
// The base can be protected, as above. The router records the running call
// for the target's most-derived object (dynamic_cast<const void*>, so the
// target must be built with RTTI, Qt's default), and a context answers
// only for its own object. The record lives on the router's thread for
// the length of the call. A method that runs for any other reason (a
// direct C++ call, a queued slot, a call into another object from inside
// a wire call) sees no call: calledFromIpc() is false and
// sendErrorReply() does nothing. That holds inside a nested event loop
// the method runs (QEventLoop::exec, QDialog::exec): the object's other
// slots that run in it see no call. It does not hold for
// QCoreApplication::processEvents, which runs those slots at the
// method's own loop level, where they see the method's call; a method
// that waits for something defers its reply instead. A sendErrorReply()
// or deferReply() made in such a slot does nothing and warns, since the
// error or deferral was most likely meant for the method's call.
//
// A call that cannot answer before its method returns (it runs a process,
// waits for the user) defers its reply: deferReply() returns an
// IpcPendingReply that the target keeps and finishes later. See
// IpcPendingReply.h for the rules. connectionId() names the client
// connection that made the call, so a target can send that client events of
// its own (IpcRouter::sendEvent, on the router that runs the call) and drop
// the client's work when the connection closes
// (IpcRouter::connectionClosed).
class PHOSPHORIPCCORE_EXPORT IpcCallContext
{
public:
    virtual ~IpcCallContext();

protected:
    IpcCallContext() = default;
    IpcCallContext(const IpcCallContext&) = delete;
    IpcCallContext& operator=(const IpcCallContext&) = delete;

    // True while the router runs a wire call on this object.
    [[nodiscard]] bool calledFromIpc() const;

    // Fails the running wire call with CALL_FAILED and `message`. A second
    // call replaces the error. Outside a wire call it does nothing. After deferReply()
    // the error still goes out when the method returns, unless the pending
    // reply has answered the call already, and the pending reply then has
    // nothing left to answer. While the access check reduces the call, ask
    // isReduced() first (see there), also after deferReply().
    void sendErrorReply(const QString& message);

    // sendErrorReply() with a `code` of the target, for a failure that a
    // client is meant to tell apart from others: one of ErrorCode where it
    // fits, else a code of the target's own. An empty code sends
    // CALL_FAILED. `detail` goes out as the `detail` member of the error,
    // which an empty object leaves out.
    void sendErrorReply(const QString& code, const QString& message, const QJsonObject& detail = {});

    // The connection that made the running wire call: a number the router
    // gives each client connection it accepts, unique in the process and
    // never reused, also across routers. 0 outside a wire call and for a
    // call that came from no connection (a direct IpcRouter::invoke).
    [[nodiscard]] quint64 connectionId() const;

    // The process ID of the client that made the running wire call: the
    // process that connected, which the router reads from the socket
    // (SO_PEERCRED) once, when it accepts the connection. The kernel gives
    // it, so a client cannot claim another process's ID. It stays the
    // connecting process's ID when that process hands the socket to
    // another or exits. 0 outside a wire call, for a call that came from
    // no connection (a direct IpcRouter::invoke), and where the router
    // could not read it (a platform other than Linux, or a failed
    // getsockopt).
    [[nodiscard]] qint64 connectionPid() const;

    // True when the application's access check reduces the running wire call
    // now (IpcAccess::Kind::Reduce, for example because the session is
    // locked). A query then leaves out its private fields. An action does
    // only the part that is allowed, and fails with SESSION_LOCKED for the
    // rest.
    //
    // Each method of the class Reduced asks, also before it sends an error.
    // The router replaces a result or an error of a reduced call with
    // SESSION_LOCKED when the target did not ask. Ask one time, after the
    // last wait of the method, and build the whole answer from that value.
    // The router cannot see an answer that mixes two of them. It forgets a
    // true answer in two cases, both while the check does not reduce the
    // call: when isReduced() tells anyone that a call is not reduced, and
    // when a direct IpcRouter::invoke returns. If the session locks again,
    // the client gets SESSION_LOCKED. This reaches the calls that run now,
    // and the deferred calls of their routers and of the router that was
    // asked. A job that answers calls of two routers with one result asks
    // both pending replies when it builds that result.
    //
    // A method that defers its reply asks IpcPendingReply::isReduced() when
    // it answers. A true answer of this function does not count for it, and
    // the function does not know the call after the method returned.
    //
    // Another object that the method calls can ask through its own context,
    // and so can a slot in a nested event loop. The answer is true when the
    // check reduces or refuses one of the calls that run now. That does
    // not count as the question of the call's target. A method that lets
    // another object build its answer therefore asks too, and gives the
    // value to that object. The router cannot tell the method from another
    // function of the same object that asks: one that the method calls, or a
    // slot that QCoreApplication::processEvents runs.
    //
    // False when no wire call runs. An event that a target sends then needs
    // the lock state from the application.
    [[nodiscard]] bool isReduced() const;

    // Defers the running wire call's reply. The router sends nothing when
    // the method returns, and drops its return value. The call is answered
    // through the returned object (finish or fail) or, if that object goes
    // away unanswered, with a CALL_ABANDONED error.
    //
    // Returns an object that holds no call (isValid() false):
    //   - outside a wire call;
    //   - on a second deferReply() in the same call (with a warning);
    //   - for a call from no connection. IpcRouter::invoke then reports
    //     InvokeOutcome::Deferred, since there is no client to answer later;
    //   - when the connection has IpcRouter::MaxPendingCallsPerConnection
    //     deferred calls waiting for their answer already. The call then
    //     fails with CALL_FAILED when the method returns, so a client
    //     cannot pile up deferred work without bound.
    [[nodiscard]] IpcPendingReply deferReply();

private:
    friend class IpcRouter;
    friend class IpcPendingReply;

    // One wire call that runs on this thread. A call made from inside
    // another (a nested event loop) keeps the outer one to restore.
    struct Call
    {
        const void* object = nullptr;
        // The thread's event loop level when the call started. A slot run
        // by a nested event loop inside the method sees a higher level,
        // and no call.
        int loopLevel = 0;
        // The error of sendErrorReply(). An empty code is CALL_FAILED.
        bool failed = false;
        // The router failed the call, and the text is its own.
        bool failedByRouter = false;
        QString code;
        QString message;
        QJsonObject detail;
        Call* outer = nullptr;
        // The router that runs the call, the connection and request it came
        // from and the connection's process (all 0 for a direct
        // IpcRouter::invoke).
        IpcRouter* router = nullptr;
        quint64 connectionId = 0;
        qint64 connectionPid = 0;
        qint64 requestId = 0;
        // The client wants no answer.
        bool noReply = false;
        // The signal that the answer of the call subscribes to, for the
        // query of a subscribe, and the target object of that signal.
        QString signalName;
        QPointer<QObject> signalObject;
        // What the access check saw, on the stack of the router, and
        // whether the target asked and was told that the call is reduced,
        // and nobody was told otherwise since.
        const IpcCallInfo* info = nullptr;
        bool toldReduced = false;
        // Set by deferReply(). pendingToken is the router's key for the
        // pending reply, 0 when the call came from no connection.
        bool deferred = false;
        quint64 pendingToken = 0;
    };
    static Call*& current();
    // Something was told that a call is not reduced, or got an answer that
    // is not. What it builds can become a part of the answer of each running
    // call, and of each deferred answer of `router` and of their routers. So
    // this clears "told reduced" for each of them, except for a call that
    // the check still reduces: then the asker runs for a function that the
    // check allows.
    static void forgetReduced(IpcRouter& router);
    [[nodiscard]] Call* call() const;
    // Warns when this object's method runs a wire call further out, at
    // another event loop level: `what` was called from a slot of a nested
    // loop and did nothing.
    void warnIfNestedInCall(const char* what) const;
};

} // namespace PhosphorIpc
