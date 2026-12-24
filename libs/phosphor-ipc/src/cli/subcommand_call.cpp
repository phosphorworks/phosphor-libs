// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include "arguments.h"
#include "client.h"

#include <PhosphorIpc/IpcProtocol.h>

#include <QDeadlineTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1String>
#include <QLatin1StringView>
#include <QString>
#include <QStringList>
#include <QTextStream>

#include <algorithm>
#include <optional>

namespace PhosphorIpcCli {

namespace {

// What a call waits for an answer when nothing else tells.
constexpr int DefaultTimeoutMs = 2000;

QString commandName()
{
    return QStringLiteral("call");
}

} // namespace

int runCall(const QStringList& args, const QString& socketPath, const Output& output)
{
    if (args.isEmpty()) {
        return failUsage(commandName(),
                         QStringLiteral("expects <target>.<fn> [VALUE...] [--arg NAME=VALUE] [--string "
                                        "NAME=VALUE] [--timeout SECONDS] [--compact] [--field PATH] [--quiet]"));
    }
    QString target;
    QString fn;
    if (!splitDotted(args.first(), &target, &fn)) {
        return failUsage(commandName(), QStringLiteral("first argument must be in the form <target>.<fn>"));
    }
    return Caller(socketPath).call(commandName(), target, fn, args.mid(1), output);
}

Caller::Caller(const QString& socketPath)
    : m_socketPath(socketPath)
{
}

bool Caller::hasSentCall() const
{
    return m_hasSentCall;
}

QJsonObject Caller::nextRequest(QLatin1StringView type, const QString& target)
{
    return {{QLatin1String(PhosphorIpc::Field::Type), type},
            {QLatin1String(PhosphorIpc::Field::Id), ++m_lastId},
            {QLatin1String(PhosphorIpc::Field::Target), target}};
}

int Caller::call(const QString& command, const QString& target, const QString& fn, const QStringList& words,
                 const Output& output)
{
    QString error;
    const std::optional<CallWords> callWords = parseCallWords(words, &error);
    if (!callWords) {
        return failUsage(command, error);
    }

    const bool isOldConnection = m_client.isConnected();
    if (!isOldConnection && !m_client.connectTo(m_socketPath)) {
        return failClient(command, m_client);
    }

    // The names, the types and the time limit of the arguments. A --timeout
    // is for both requests together.
    const int givenMs = callWords->timeoutMs.value_or(DefaultTimeoutMs);
    const QDeadlineTimer deadline = givenMs > 0 ? QDeadlineTimer(givenMs) : QDeadlineTimer(QDeadlineTimer::Forever);
    const auto askForSchema = [&](int limitMs) {
        return m_client.request(nextRequest(QLatin1StringView(PhosphorIpc::RequestType::Schema), target), limitMs);
    };
    std::optional<QJsonObject> schema = askForSchema(givenMs);
    if (!schema && isOldConnection && m_client.failure() == Client::Failure::ConnectionLost) {
        // No event loop runs between two calls, so only the request shows that
        // the server went away since the last one. It can be back.
        if (!m_client.connectTo(m_socketPath)) {
            return failClient(command, m_client);
        }
        schema = askForSchema(
            callWords->timeoutMs && givenMs > 0 ? std::max(1, static_cast<int>(deadline.remainingTime())) : givenMs);
    }
    if (!schema) {
        const int code = failClient(command, m_client);
        // The call itself did not go out.
        return m_client.failure() == Client::Failure::ConnectionLost ? ExitNoConnection : code;
    }
    if (isErrorFrame(*schema)) {
        return printServerError(command, *schema);
    }
    QJsonArray forms;
    const QJsonArray functions =
        schema->value(QLatin1String(PhosphorIpc::Field::Result)).toObject().value(QLatin1String("functions")).toArray();
    for (const QJsonValue& function : functions) {
        if (function.toObject().value(QLatin1String("name")).toString() == fn) {
            forms.append(function);
        }
    }
    if (forms.isEmpty()) {
        // As the server answers a call to it.
        return printServerError(
            command,
            {{QLatin1String(PhosphorIpc::Field::Code), QLatin1String(PhosphorIpc::ErrorCode::NoSuchFn)},
             {QLatin1String(PhosphorIpc::Field::Message),
              QStringLiteral("target '%1' has no function '%2'").arg(target, fn)}});
    }
    const std::optional<PlannedCall> call = planCall(*callWords, forms, &error);
    if (!call) {
        return failUsage(command, QStringLiteral("%1.%2: %3").arg(target, fn, error));
    }
    if (callWords->timeoutMs && deadline.hasExpired()) {
        return failWith(command, QStringLiteral("timed out before the call went out"), ExitTimeout);
    }
    int timeoutMs = call->timeoutMs > 0 ? call->timeoutMs : DefaultTimeoutMs;
    if (callWords->timeoutMs) {
        timeoutMs = givenMs == 0 ? 0 : std::max(1, static_cast<int>(deadline.remainingTime()));
    }

    QJsonObject req = nextRequest(QLatin1StringView(PhosphorIpc::RequestType::Call), target);
    req.insert(QLatin1String(PhosphorIpc::Field::Fn), fn);
    req.insert(QLatin1String(PhosphorIpc::Field::Args), call->args);

    // Events the target sends to this call go to stderr as they arrive, one
    // compact JSON line each, so that stdout carries only the result.
    const auto resp = m_client.request(req, timeoutMs, [&output](const QJsonObject& event) {
        if (!output.quiet) {
            QTextStream(stderr) << jsonForTerminal(QJsonDocument(event), QJsonDocument::Compact) << "\n";
        }
    });
    m_hasSentCall = m_hasSentCall || resp || m_client.failure() != Client::Failure::NotConnected;
    if (!resp) {
        return failClient(command, m_client);
    }
    if (isErrorFrame(*resp)) {
        return printServerError(command, *resp);
    }
    return printResult(resp->value(QLatin1String(PhosphorIpc::Field::Result)), output, command);
}

} // namespace PhosphorIpcCli
