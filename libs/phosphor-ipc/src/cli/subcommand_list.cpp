// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include "client.h"

#include <PhosphorIpc/IpcProtocol.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTextStream>

namespace PhosphorIpcCli {

int runList(const QStringList& args, const QString& socketPath, const Output& output)
{
    QTextStream out(stdout);
    QTextStream err(stderr);
    const QString command = QStringLiteral("list");

    if (!args.isEmpty()) {
        return failUsage(command, QStringLiteral("takes no arguments"));
    }
    if (!output.field.isEmpty()) {
        return failUsage(command, QStringLiteral("prints names, which have no --field"));
    }

    Client client;
    if (!client.connectTo(socketPath)) {
        return failClient(command, client);
    }

    QJsonObject req;
    req.insert(QLatin1String(PhosphorIpc::Field::Type), QLatin1String(PhosphorIpc::RequestType::List));
    req.insert(QLatin1String(PhosphorIpc::Field::Id), 1);

    const auto resp = client.request(req);
    if (!resp.has_value()) {
        return failClient(command, client);
    }
    if (isErrorFrame(*resp)) {
        return printServerError(command, *resp);
    }
    const QJsonArray names = resp->value(QLatin1String(PhosphorIpc::Field::Result)).toArray();
    QStringList sorted;
    sorted.reserve(names.size());
    for (const QJsonValue& v : names) {
        if (!v.isString()) {
            // Server contract is string[]; non-string entries are a
            // protocol violation, log to stderr but keep going so a
            // partial list still surfaces.
            err << programName() << " list: ignoring non-string entry in result array\n";
            continue;
        }
        sorted.append(v.toString());
    }
    if (output.quiet) {
        return ExitSuccess;
    }
    // Stable output regardless of QHash insertion order.
    sorted.sort();
    for (const QString& name : sorted) {
        // Target names come from server-side QString registrations
        // and are theoretically attacker-controlled in adversarial
        // setups. Use the strict single-line variant so a name
        // containing a stray newline can't break the line-per-
        // target output framing.
        out << sanitiseForSingleLine(name) << "\n";
    }
    return isWritten(out) ? ExitSuccess : failOutput(command);
}

} // namespace PhosphorIpcCli
