// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include "arguments.h"
#include "client.h"

#include <PhosphorIpc/IpcProtocol.h>

#include <QCborValue>
#include <QDeadlineTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1String>
#include <QLatin1StringView>
#include <QLocale>
#include <QString>
#include <QStringList>
#include <QTextStream>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace PhosphorIpcCli {

namespace {

// What a call waits for an answer when nothing else tells.
constexpr int DefaultTimeoutMs = 2000;

QString commandName()
{
    return QStringLiteral("call");
}

QJsonObject request(QLatin1StringView type, int id, const QString& target)
{
    return {{QLatin1String(PhosphorIpc::Field::Type), type},
            {QLatin1String(PhosphorIpc::Field::Id), id},
            {QLatin1String(PhosphorIpc::Field::Target), target}};
}

// Prints an object or an array as JSON, and another value alone.
void printResult(const QJsonValue& result)
{
    QTextStream out(stdout);
    // A string comes without quotes, which is easier to pipe.
    if (result.isObject()) {
        out << jsonForTerminal(QJsonDocument(result.toObject()), QJsonDocument::Indented);
    } else if (result.isArray()) {
        out << jsonForTerminal(QJsonDocument(result.toArray()), QJsonDocument::Indented);
    } else if (result.isString()) {
        out << sanitiseForTerminal(result.toString()) << "\n";
    } else if (result.isNull()) {
        // void return, print nothing.
    } else if (result.isBool()) {
        out << (result.toBool() ? QStringLiteral("true") : QStringLiteral("false")) << "\n";
    } else if (const QCborValue number = QCborValue::fromJsonValue(result); number.isInteger()) {
        // A double would round one above 2^53.
        out << number.toInteger() << "\n";
    } else if (result.isDouble()) {
        // Avoid trailing .0 on integer-valued doubles. Guard against
        // out-of-range doubles before casting to qint64: a result
        // beyond +-2^63 would be UB on cast. isfinite() and the
        // range check together cover NaN, +/-inf, and overflow.
        // INT64_MIN is exact as a double (single-bit mantissa at
        // -2^63); using numeric_limits dodges the "integer literal
        // too large to be represented" warning some compilers emit
        // for `-9223372036854775808` even when followed by `.0`.
        // Matches the equivalent boundary computation in
        // phosphor-libs/libs/phosphor-ipc/src/ipcprotocol.cpp::parseIntegralJsonNumber.
        const double d = result.toDouble();
        constexpr double Int64Min = static_cast<double>(std::numeric_limits<qint64>::min());
        constexpr double Int64Max = 9223372036854775808.0; // 2^63, one past max
        if (std::isfinite(d) && d >= Int64Min && d < Int64Max && d == static_cast<double>(static_cast<qint64>(d))) {
            out << static_cast<qint64>(d) << "\n";
        } else {
            out << QString::number(d, 'g', QLocale::FloatingPointShortest) << "\n";
        }
    }
}

} // namespace

int runCall(const QStringList& args, const QString& socketPath)
{
    if (args.isEmpty()) {
        return failUsage(commandName(),
                         QStringLiteral("expects <target>.<fn> [VALUE...] [--arg NAME=VALUE] [--string "
                                        "NAME=VALUE] [--timeout SECONDS]"));
    }
    QString target;
    QString fn;
    if (!splitDotted(args.first(), &target, &fn)) {
        return failUsage(commandName(), QStringLiteral("first argument must be in the form <target>.<fn>"));
    }
    return callFunction(target, fn, args.mid(1), socketPath);
}

int callFunction(const QString& target, const QString& fn, const QStringList& words, const QString& socketPath)
{
    QString error;
    const std::optional<CallWords> callWords = parseCallWords(words, &error);
    if (!callWords) {
        return failUsage(commandName(), error);
    }

    Client client;
    if (!client.connectTo(socketPath)) {
        return failClient(commandName(), client);
    }

    // The names, the types and the time limit of the arguments. A --timeout
    // is for both requests together.
    const int givenMs = callWords->timeoutMs.value_or(DefaultTimeoutMs);
    const QDeadlineTimer deadline = givenMs > 0 ? QDeadlineTimer(givenMs) : QDeadlineTimer(QDeadlineTimer::Forever);
    const auto schema =
        client.request(request(QLatin1StringView(PhosphorIpc::RequestType::Schema), 1, target), givenMs);
    if (!schema) {
        const int code = failClient(commandName(), client);
        // The call itself did not go out.
        return client.failure() == Client::Failure::ConnectionLost ? ExitNoConnection : code;
    }
    if (isErrorFrame(*schema)) {
        return printServerError(commandName(), *schema);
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
            commandName(),
            {{QLatin1String(PhosphorIpc::Field::Code), QLatin1String(PhosphorIpc::ErrorCode::NoSuchFn)},
             {QLatin1String(PhosphorIpc::Field::Message),
              QStringLiteral("target '%1' has no function '%2'").arg(target, fn)}});
    }
    const std::optional<PlannedCall> call = planCall(*callWords, forms, &error);
    if (!call) {
        return failUsage(commandName(), QStringLiteral("%1.%2: %3").arg(target, fn, error));
    }
    int timeoutMs = call->timeoutMs > 0 ? call->timeoutMs : DefaultTimeoutMs;
    if (callWords->timeoutMs) {
        timeoutMs = givenMs == 0 ? 0 : std::max(1, static_cast<int>(deadline.remainingTime()));
    }

    QJsonObject req = request(QLatin1StringView(PhosphorIpc::RequestType::Call), 2, target);
    req.insert(QLatin1String(PhosphorIpc::Field::Fn), fn);
    req.insert(QLatin1String(PhosphorIpc::Field::Args), call->args);

    // Events the target sends to this call go to stderr as they arrive, one
    // compact JSON line each, so that stdout carries only the result.
    const auto resp = client.request(req, timeoutMs, [](const QJsonObject& event) {
        QTextStream(stderr) << jsonForTerminal(QJsonDocument(event), QJsonDocument::Compact) << "\n";
    });
    if (!resp) {
        return failClient(commandName(), client);
    }
    if (isErrorFrame(*resp)) {
        return printServerError(commandName(), *resp);
    }
    printResult(resp->value(QLatin1String(PhosphorIpc::Field::Result)));
    return ExitSuccess;
}

} // namespace PhosphorIpcCli
