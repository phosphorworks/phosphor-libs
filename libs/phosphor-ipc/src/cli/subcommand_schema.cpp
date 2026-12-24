// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include "client.h"

#include <PhosphorIpc/IpcProtocol.h>

#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTextStream>

namespace PhosphorIpcCli {

int runSchema(const QStringList& args, const QString& socketPath)
{
    QTextStream out(stdout);
    QTextStream err(stderr);
    const QString command = QStringLiteral("schema");
    if (args.size() != 1) {
        return failUsage(command, QStringLiteral("expects exactly one argument: <target>"));
    }
    const QString target = args.first();

    Client client;
    if (!client.connectTo(socketPath)) {
        return failClient(command, client);
    }

    QJsonObject req;
    req.insert(QLatin1String(PhosphorIpc::Field::Type), QLatin1String(PhosphorIpc::RequestType::Schema));
    req.insert(QLatin1String(PhosphorIpc::Field::Id), 1);
    req.insert(QLatin1String(PhosphorIpc::Field::Target), target);

    const auto resp = client.request(req);
    if (!resp.has_value()) {
        return failClient(command, client);
    }
    if (isErrorFrame(*resp)) {
        return printServerError(command, *resp);
    }
    const QJsonValue resultValue = resp->value(QLatin1String(PhosphorIpc::Field::Result));
    if (!resultValue.isObject()) {
        // Defensive: server contract is `result` is the schema
        // object. A non-object result is a protocol violation that
        // would otherwise pretty-print as `{}` with exit 0,
        // silently misleading.
        err << programName() << " schema: protocol error: server returned non-object result\n";
        return ExitError;
    }
    out << jsonForTerminal(QJsonDocument(resultValue.toObject()), QJsonDocument::Indented);
    return ExitSuccess;
}

} // namespace PhosphorIpcCli
