// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpc/IpcCallContext.h>

#include <PhosphorIpc/IpcRouter.h>

#include <QThread>
#include <QtGlobal>

namespace PhosphorIpc {

IpcCallContext::~IpcCallContext() = default;

IpcCallContext::Call*& IpcCallContext::current()
{
    thread_local Call* call = nullptr;
    return call;
}

IpcCallContext::Call* IpcCallContext::call() const
{
    Call* running = current();
    // The most-derived object: the router records the same address for the
    // QObject that it invokes, whatever the access of this base. The loop
    // level tells the method itself from a slot that a nested event loop
    // inside it runs on the same object.
    return running && running->object == dynamic_cast<const void*>(this)
            && running->loopLevel == QThread::currentThread()->loopLevel()
        ? running
        : nullptr;
}

bool IpcCallContext::calledFromIpc() const
{
    return call() != nullptr;
}

void IpcCallContext::warnIfNestedInCall(const char* what) const
{
    const int level = QThread::currentThread()->loopLevel();
    for (const Call* running = current(); running; running = running->outer) {
        if (running->object == dynamic_cast<const void*>(this) && running->loopLevel != level) {
            qWarning(
                "PhosphorIpc::IpcCallContext::%s: called from a nested event loop inside a wire call on this "
                "object, not from the call; it does nothing (defer the reply instead of waiting in a loop)",
                what);
            return;
        }
    }
}

void IpcCallContext::sendErrorReply(const QString& message)
{
    sendErrorReply(QString(), message);
}

void IpcCallContext::sendErrorReply(const QString& code, const QString& message, const QJsonObject& detail)
{
    if (Call* running = call()) {
        running->failed = true;
        running->failedByRouter = false;
        running->code = code;
        running->message = message;
        running->detail = detail;
        return;
    }
    warnIfNestedInCall("sendErrorReply");
}

quint64 IpcCallContext::connectionId() const
{
    const Call* running = call();
    return running ? running->connectionId : 0;
}

qint64 IpcCallContext::connectionPid() const
{
    const Call* running = call();
    return running ? running->connectionPid : 0;
}

bool IpcCallContext::isReduced() const
{
    bool reduced = false;
    if (Call* running = call()) {
        reduced = running->router->isReducedNow(*running->info);
        running->toldReduced = reduced;
    } else {
        // Another object, or a slot of a nested event loop. It works for one
        // of the running calls, and nothing tells which. "Reduced" does not
        // go into their records, because their targets did not ask.
        for (const Call* outer = current(); outer && !reduced; outer = outer->outer) {
            reduced = outer->router->isReducedNow(*outer->info);
        }
    }
    if (!reduced && current()) {
        forgetReduced(*current()->router);
    }
    return reduced;
}

void IpcCallContext::forgetReduced(IpcRouter& router)
{
    router.forgetReducedPendingCalls();
    for (Call* running = current(); running; running = running->outer) {
        if (!running->router->isReducedNow(*running->info)) {
            running->toldReduced = false;
        }
        if (running->router != &router) {
            running->router->forgetReducedPendingCalls();
        }
    }
}

IpcPendingReply IpcCallContext::deferReply()
{
    Call* running = call();
    if (!running) {
        warnIfNestedInCall("deferReply");
        return {};
    }
    if (running->deferred) {
        // The first pending reply holds the call. Handing out a second
        // would give the client two answers to one request.
        qWarning(
            "PhosphorIpc::IpcCallContext::deferReply: the call is deferred already; the second deferral holds "
            "no call");
        return IpcPendingReply(running->router, *running->info);
    }
    running->deferred = true;
    // A direct IpcRouter::invoke has no client to answer later.
    if (running->connectionId == 0) {
        return IpcPendingReply(running->router, *running->info);
    }
    return running->router->deferCall(*running);
}

} // namespace PhosphorIpc
