// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorIpc/IpcPendingReply.h>

#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcRouter.h>

#include <QThread>

#include <optional>
#include <utility>

namespace PhosphorIpc {

IpcPendingReply::IpcPendingReply() = default;

IpcPendingReply::IpcPendingReply(IpcRouter* router, quint64 token, const IpcCallInfo& info)
    : m_router(router)
    , m_token(token)
    , m_connectionId(info.connectionId)
    , m_info(info)
{
}

IpcPendingReply::IpcPendingReply(IpcRouter* router, const IpcCallInfo& info)
    : m_router(router)
    , m_info(info)
{
}

IpcPendingReply::~IpcPendingReply()
{
    abandon();
}

IpcPendingReply::IpcPendingReply(IpcPendingReply&& other) noexcept
    : m_router(std::move(other.m_router))
    , m_token(std::exchange(other.m_token, 0))
    , m_connectionId(std::exchange(other.m_connectionId, 0))
    , m_info(std::exchange(other.m_info, std::nullopt))
{
}

IpcPendingReply& IpcPendingReply::operator=(IpcPendingReply&& other) noexcept
{
    if (this != &other) {
        abandon();
        m_router = std::move(other.m_router);
        m_token = std::exchange(other.m_token, 0);
        m_connectionId = std::exchange(other.m_connectionId, 0);
        m_info = std::exchange(other.m_info, std::nullopt);
    }
    return *this;
}

bool IpcPendingReply::isValid() const
{
    return m_token != 0;
}

quint64 IpcPendingReply::connectionId() const
{
    return m_connectionId;
}

bool IpcPendingReply::isReduced() const
{
    if (!m_info) {
        return false;
    }
    if (!m_router) {
        // Nothing is left to ask.
        return true;
    }
    const bool onRouterThread = m_router->thread() == QThread::currentThread();
    Q_ASSERT(onRouterThread);
    if (!onRouterThread) {
        qWarning("PhosphorIpc::IpcPendingReply::isReduced: called off the router's thread; the call counts as reduced");
        return true;
    }
    const bool reduced = m_router->isReducedNow(*m_info);
    m_router->noteToldReduced(m_token, reduced);
    if (!reduced) {
        IpcCallContext::forgetReduced(*m_router);
    }
    return reduced;
}

quint64 IpcPendingReply::takeToken()
{
    if (!m_router) {
        // The router went, and with it the call: nothing can answer it.
        m_token = 0;
        return 0;
    }
    if (m_token == 0) {
        return 0;
    }
    // The router's books are not thread-safe. Off its thread the call
    // stays here, for an answer on the router's thread.
    const bool onRouterThread = m_router->thread() == QThread::currentThread();
    Q_ASSERT(onRouterThread);
    if (!onRouterThread) {
        qWarning("PhosphorIpc::IpcPendingReply: used off the router's thread; the call is not answered here");
        return 0;
    }
    // Give up the call before answering: whatever comes next, a second
    // finish() or fail() finds nothing to answer.
    return std::exchange(m_token, 0);
}

bool IpcPendingReply::finish(const QJsonValue& result)
{
    const quint64 token = takeToken();
    return token != 0 && m_router->finishPendingCall(token, result);
}

bool IpcPendingReply::fail(const QString& message)
{
    return fail(QString(), message);
}

bool IpcPendingReply::fail(const QString& code, const QString& message)
{
    return fail(code, message, QJsonObject());
}

bool IpcPendingReply::fail(const QString& code, const QString& message, const QJsonObject& detail)
{
    const quint64 token = takeToken();
    return token != 0
        && m_router->failPendingCall(token, code.isEmpty() ? QString::fromUtf8(ErrorCode::CallFailed) : code, message,
                                     detail);
}

void IpcPendingReply::abandon()
{
    if (const quint64 token = takeToken(); token != 0) {
        m_router->abandonPendingCall(token);
    }
}

} // namespace PhosphorIpc
