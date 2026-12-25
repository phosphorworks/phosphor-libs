// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include "inspector.h"
#include "schematext.h"

#include <PhosphorIpc/IpcProtocol.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QLatin1String>
#include <QLatin1StringView>
#include <QString>
#include <QStringList>
#include <QTextStream>

#include <optional>

namespace PhosphorIpcCli {

namespace {

int failNotFound(const QString& command, const char* code, const QString& message)
{
    return printServerError(command,
                            {{QLatin1String(PhosphorIpc::Field::Code), QLatin1String(code)},
                             {QLatin1String(PhosphorIpc::Field::Message), message}});
}

// Prints the functions and the events, with an empty line between two.
int printEntries(const QString& command, const QString& target, const QJsonArray& functions, const QJsonArray& events,
                 const Output& output)
{
    if (output.quiet) {
        return ExitSuccess;
    }
    QTextStream out(stdout);
    bool isFirst = true;
    const auto separate = [&out, &isFirst] {
        if (!isFirst) {
            out << "\n";
        }
        isFirst = false;
    };
    for (const QJsonValue& function : functions) {
        separate();
        writeFunction(out, target, function.toObject());
    }
    for (const QJsonValue& event : events) {
        separate();
        writeEvent(out, programName(), target, event.toObject());
    }
    return isWritten(out) ? ExitSuccess : failOutput(command);
}

int failField(const QString& command)
{
    return failUsage(command, QStringLiteral("prints text, which has no --field"));
}

// The function or the event <target>.<name>. The names can have dots, so each
// dot can be the one between them, the last one first.
int printNamed(Inspector& inspector, const QString& command, const QString& word, bool withEvents, const Output& output)
{
    QString firstTarget;
    // The error when a target of the word is there.
    QString noFunction;
    for (qsizetype dot = word.size(); dot > 0 && (dot = word.lastIndexOf(QLatin1Char('.'), dot - 1)) > 0;) {
        const QString target = word.left(dot);
        const QString name = word.mid(dot + 1);
        const std::optional<QJsonObject> schema = inspector.schema(target);
        if (!schema) {
            if (!inspector.isTargetMissing()) {
                return inspector.fail(command);
            }
            if (firstTarget.isEmpty()) {
                firstTarget = target;
            }
            continue;
        }
        const QJsonArray functions = entriesNamed(*schema, QLatin1StringView("functions"), name);
        const QJsonArray events = withEvents ? entriesNamed(*schema, QLatin1StringView("signals"), name) : QJsonArray();
        if (!functions.isEmpty() || !events.isEmpty()) {
            return printEntries(command, target, functions, events, output);
        }
        if (noFunction.isEmpty()) {
            noFunction = (withEvents ? QStringLiteral("target '%1' has no function or event '%2'")
                                     : QStringLiteral("target '%1' has no function '%2'"))
                             .arg(target, name);
        }
    }
    if (!noFunction.isEmpty()) {
        return failNotFound(command, PhosphorIpc::ErrorCode::NoSuchFn, noFunction);
    }
    return failNotFound(command, PhosphorIpc::ErrorCode::NoSuchTarget,
                        firstTarget.isEmpty() ? QStringLiteral("no target '%1'").arg(word)
                                              : QStringLiteral("no target '%1' or '%2'").arg(word, firstTarget));
}

} // namespace

int runHelp(const QStringList& args, const QString& socketPath, const Output& output)
{
    const QString command = QStringLiteral("help");
    if (args.size() != 1 || args.first().isEmpty() || args.first().startsWith(QLatin1Char('-'))) {
        return failUsage(command, QStringLiteral("expects <target> or <target>.<name>"));
    }
    if (!output.field.isEmpty()) {
        return failField(command);
    }
    const QString word = args.first();
    Inspector inspector(socketPath);
    if (const std::optional<QJsonObject> schema = inspector.schema(word)) {
        if (output.quiet) {
            return ExitSuccess;
        }
        QTextStream out(stdout);
        writeTarget(out, word, *schema);
        return isWritten(out) ? ExitSuccess : failOutput(command);
    }
    if (!inspector.isTargetMissing()) {
        return inspector.fail(command);
    }
    return printNamed(inspector, command, word, true, output);
}

int runWordHelp(const QString& word, const QString& socketPath, const Output& output)
{
    const QString command = QStringLiteral("call");
    if (!output.field.isEmpty()) {
        return failField(command);
    }
    Inspector inspector(socketPath);
    return printNamed(inspector, command, word, false, output);
}

int runFunctionHelp(const QString& target, const QString& fn, const QString& socketPath, const Output& output)
{
    const QString command = QStringLiteral("call");
    if (!output.field.isEmpty()) {
        return failField(command);
    }
    Inspector inspector(socketPath);
    const std::optional<QJsonObject> schema = inspector.schema(target);
    if (!schema) {
        return inspector.fail(command);
    }
    const QJsonArray functions = entriesNamed(*schema, QLatin1StringView("functions"), fn);
    if (functions.isEmpty()) {
        return failNotFound(command, PhosphorIpc::ErrorCode::NoSuchFn,
                            QStringLiteral("target '%1' has no function '%2'").arg(target, fn));
    }
    return printEntries(command, target, functions, {}, output);
}

} // namespace PhosphorIpcCli
