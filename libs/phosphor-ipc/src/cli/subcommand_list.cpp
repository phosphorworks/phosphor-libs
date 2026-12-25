// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include "inspector.h"
#include "schematext.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QLatin1String>
#include <QString>
#include <QStringList>
#include <QTextStream>

#include <optional>
#include <utility>

namespace PhosphorIpcCli {

int runList(const QStringList& args, const QString& socketPath, const Output& output)
{
    const QString command = QStringLiteral("list");
    bool showsFunctions = false;
    for (const QString& word : args) {
        if (word != QLatin1String("--all")) {
            return failUsage(command, QStringLiteral("takes only --all, got '%1'").arg(word));
        }
        showsFunctions = true;
    }
    if (!output.field.isEmpty()) {
        return failUsage(command, QStringLiteral("prints names, which have no --field"));
    }

    Inspector inspector(socketPath);
    const std::optional<QStringList> targets = inspector.targets();
    if (!targets) {
        return inspector.fail(command);
    }
    // Target names come from server-side QString registrations
    // and are theoretically attacker-controlled in adversarial
    // setups. Use the strict single-line variant so a name
    // containing a stray newline can't break the line-per-
    // target output framing. The same for the names of the functions.
    QStringList lines;
    for (const QString& target : *targets) {
        if (!showsFunctions) {
            lines.append(sanitiseForSingleLine(target));
            continue;
        }
        const std::optional<QJsonObject> schema = inspector.schema(target);
        if (!schema) {
            if (inspector.isTargetMissing()) {
                continue; // it went away after the list
            }
            return inspector.fail(command);
        }
        const QJsonArray functions = schema->value(QLatin1String("functions")).toArray();
        for (const QJsonValue& function : functions) {
            lines.append(sanitiseForSingleLine(target + QLatin1Char('.') + signature(function.toObject())));
        }
    }
    if (output.quiet) {
        return ExitSuccess;
    }
    QTextStream out(stdout);
    for (const QString& line : std::as_const(lines)) {
        out << line << "\n";
    }
    return isWritten(out) ? ExitSuccess : failOutput(command);
}

} // namespace PhosphorIpcCli
