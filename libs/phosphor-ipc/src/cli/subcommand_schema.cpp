// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include "inspector.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <optional>

namespace PhosphorIpcCli {

int runSchema(const QStringList& args, const QString& socketPath, const Output& output)
{
    const QString command = QStringLiteral("schema");
    if (args.size() != 1) {
        return failUsage(command, QStringLiteral("expects exactly one argument: <target>"));
    }
    Inspector inspector(socketPath);
    const std::optional<QJsonObject> schema = inspector.schema(args.first());
    return schema ? printResult(*schema, output, command) : inspector.fail(command);
}

} // namespace PhosphorIpcCli
