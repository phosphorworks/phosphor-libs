// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QJsonArray>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QtTypes>

#include <functional>
#include <optional>

// The tables of a target's functions and events
// (IpcRouter::setFunctionInfo, IpcRouter::setEventInfo) and the access
// check that an application gives its router (IpcRouter::setAccessCheck).
//
// The schema of the target carries what the tables say
// (IpcSchemaGenerator.h). A description is one sentence.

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

// What a setter does with its value.
enum class IpcEffect {
    // The value goes into the settings, and stays after a restart.
    Saved,
    // The value goes away with the program, or before.
    Temporary,
};

// One argument of a function or of an event.
struct IpcArgumentInfo
{
    // The name of the parameter in the declaration.
    QString name;
    QString description = {};
    // The type in JSON Schema, where the declaration does not name it: an
    // untyped parameter of a QML function, or a type of the program.
    QString type = {};
    // The value that a client sends when its user gives none. Undefined: the
    // argument has no default.
    QJsonValue defaultValue = QJsonValue(QJsonValue::Undefined);
    // Every value that the argument takes. Empty: any value of its type.
    // For an argument of the type "array", the values and the range are
    // those of each entry.
    QJsonArray allowedValues = {};
    std::optional<double> minimum = {};
    std::optional<double> maximum = {};
    // The unit of a number, such as "ms" or "px".
    QString unit = {};
};

// One field of a result that is an object, or a list of objects.
struct IpcResultField
{
    // The name of the member. A dot leads to the member of an inner object,
    // as in "mode.width".
    QString name;
    QString description = {};
    // The type in JSON Schema: "string", "integer", "number", "boolean",
    // "array" or "object".
    QString type = {};
    QString unit = {};
    // The answer of a reduced call leaves the field out.
    bool isPrivate = false;
};

// The result of a function.
struct IpcResultInfo
{
    QString description = {};
    // The type in JSON Schema, where the declaration does not name it: a
    // function that defers its reply returns nothing. A type of the
    // declaration stays.
    QString type = {};
    // For a list, the fields of each entry.
    QList<IpcResultField> fields = {};
};

// An error that a function answers with, beside those of the router.
struct IpcErrorInfo
{
    QString code;
    QString description = {};
};

// One function of a target, for every overload of its name.
struct IpcFunctionInfo
{
    QString name;
    // Empty: the function has no class. An access check refuses such a
    // function while the session is locked.
    std::optional<IpcLockClass> lockClass = {};
    // How long the answer can take, in milliseconds. A client can wait that
    // long, and PhosphorIpcCli does. The router does not enforce it: the
    // schema gives it to clients. 0: not given.
    int timeoutMs = 0;
    QString description = {};
    // In any order: the schema finds each by its name.
    QList<IpcArgumentInfo> arguments = {};
    IpcResultInfo result = {};
    QList<IpcErrorInfo> errors = {};
    // For a setter.
    std::optional<IpcEffect> effect = {};
};

// One event of a target.
struct IpcEventInfo
{
    QString name;
    QString description = {};
    QList<IpcArgumentInfo> arguments = {};
    // The function of the same target that returns the state that the event
    // tells about. It takes no argument. A client can run it as the query of
    // its subscribe (IpcClient::subscribeWithQuery).
    QString query = {};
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
    QString code = {};
    QString message = {};
};

// Runs inside the router. It must return at once. It must not throw, run an
// event loop, call the router or delete a target.
using IpcAccessCheck = std::function<IpcAccess(const IpcCallInfo&)>;

} // namespace PhosphorIpc
