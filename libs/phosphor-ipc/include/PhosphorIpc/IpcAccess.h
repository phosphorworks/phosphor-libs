// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QString>
#include <QtTypes>

#include <functional>
#include <optional>

// The function table of a target (IpcRouter::setFunctionInfo) and the
// access check that an application gives its router
// (IpcRouter::setAccessCheck).

namespace PhosphorIpc {

// What a function does while the session is locked. The router does not
// know the session: the application's access check reads the class.
enum class IpcLockClass {
    // The call is refused.
    Refused,
    // The function works, but does less: a query leaves out its private
    // fields, and an action does only the part that is allowed. The target
    // asks isReduced(). Without that question, the client gets
    // SESSION_LOCKED in place of the answer.
    Reduced,
    // The function works as it does while the session is unlocked.
    Allowed,
};

// One function of a target, for every overload of its name.
struct IpcFunctionInfo
{
    QString name;
    // Empty: the function has no class. An access check refuses such a
    // function while the session is locked.
    std::optional<IpcLockClass> lockClass;
    // How long the answer can take, in milliseconds. A client can wait that
    // long. The router only keeps the value (IpcRouter::functionInfo), and
    // the call subcommand of PhosphorIpcCli does not read it. 0: not given.
    int timeoutMs = 0;
};

// The call that an access check decides about.
struct IpcCallInfo
{
    QString target;
    QString function;
    // The class of the function table. Empty: the function has no class.
    std::optional<IpcLockClass> lockClass;
    // The connection that made the call and its process, as
    // IpcCallContext::connectionId() and connectionPid() give them. Both
    // are 0 for a direct IpcRouter::invoke.
    quint64 connectionId = 0;
    qint64 connectionPid = 0;
};

// The decision of an access check.
struct IpcAccess
{
    enum class Kind {
        // The call runs.
        Allow,
        // The call runs, and isReduced() is true for it.
        Reduce,
        // The call does not run. The client gets the error `code` with
        // `message`.
        Deny,
    };
    Kind kind = Kind::Allow;
    // For Deny. An empty code is ACCESS_DENIED, and an empty message gets a
    // text that names the function.
    QString code;
    QString message;
};

// Runs inside the router. It must return at once. It must not throw, run an
// event loop, call the router or delete a target.
using IpcAccessCheck = std::function<IpcAccess(const IpcCallInfo&)>;

} // namespace PhosphorIpc
