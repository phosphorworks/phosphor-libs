// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include "arguments.h"
#include "client.h"
#include "schematext.h"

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

bool isTargetMissing(const QJsonObject& response)
{
    return isErrorFrame(response)
        && response.value(QLatin1String(PhosphorIpc::Field::Code)).toString()
        == QLatin1String(PhosphorIpc::ErrorCode::NoSuchTarget);
}

// The forms of the function in the answer to a schema request.
QJsonArray functionsNamed(const QJsonObject& response, const QString& fn)
{
    return entriesNamed(response.value(QLatin1String(PhosphorIpc::Field::Result)).toObject(),
                        QLatin1StringView("functions"), fn);
}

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
    return Caller(socketPath).callWord(commandName(), args.first(), args.mid(1), output);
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
    return run(command, target, fn, false, words, output);
}

int Caller::callWord(const QString& command, const QString& word, const QStringList& words, const Output& output)
{
    QString target;
    QString fn;
    static_cast<void>(splitDotted(word, &target, &fn));
    return run(command, target, fn, true, words, output);
}

int Caller::run(const QString& command, QString target, QString fn, bool canMoveDot, const QStringList& words,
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
    const auto remainingMs = [&] {
        return callWords->timeoutMs && givenMs > 0 ? std::max(1, static_cast<int>(deadline.remainingTime())) : givenMs;
    };
    std::optional<QJsonObject> schema = askForSchema(givenMs);
    if (!schema && isOldConnection && m_client.failure() == Client::Failure::ConnectionLost) {
        // No event loop runs between two calls, so only the request shows that
        // the server went away since the last one. It can be back.
        if (!m_client.connectTo(m_socketPath)) {
            return failClient(command, m_client);
        }
        schema = askForSchema(remainingMs());
    }
    // Each dot can be the one between the target and the function.
    struct Try
    {
        QJsonObject schema;
        QString target;
        QString fn;
    };
    std::optional<Try> best; // the one whose error helps most
    while (canMoveDot && schema && (isTargetMissing(*schema) || !isErrorFrame(*schema))
           && functionsNamed(*schema, fn).isEmpty()) {
        if (!best || (isErrorFrame(best->schema) && !isErrorFrame(*schema))) {
            best = Try{*schema, target, fn};
        }
        const qsizetype dot = target.lastIndexOf(QLatin1Char('.'));
        if (dot <= 0) {
            schema = best->schema;
            target = best->target;
            fn = best->fn;
            break;
        }
        fn = target.mid(dot + 1) + QLatin1Char('.') + fn;
        target.truncate(dot);
        schema = askForSchema(remainingMs());
    }
    if (!schema) {
        const int code = failClient(command, m_client);
        // The call itself did not go out.
        return m_client.failure() == Client::Failure::ConnectionLost ? ExitNoConnection : code;
    }
    if (isErrorFrame(*schema)) {
        return printServerError(command, *schema);
    }
    const QJsonArray forms = functionsNamed(*schema, fn);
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
