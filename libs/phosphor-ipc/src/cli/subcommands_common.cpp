// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include <PhosphorIpc/IpcProtocol.h>

#include <QChar>
#include <QCoreApplication>
#include <QJsonValue>
#include <QLatin1String>
#include <QLatin1StringView>
#include <QTextStream>

namespace PhosphorIpcCli {

int failUsage(const QString& command, const QString& message)
{
    QTextStream(stderr) << programName() << (command.isEmpty() ? QString() : QLatin1Char(' ') + command) << ": "
                        << sanitiseForSingleLine(message) << "\n";
    return ExitUsage;
}

int failClient(const QString& command, const Client& client)
{
    int code = ExitError;
    switch (client.failure()) {
    case Client::Failure::NotConnected:
        code = ExitNoConnection;
        break;
    case Client::Failure::TimedOut:
        code = ExitTimeout;
        break;
    case Client::Failure::ConnectionLost:
        break;
    }
    return failWith(command, client.errorMessage(), code);
}

int failWith(const QString& command, const QString& message, int code)
{
    QTextStream(stderr) << programName() << " " << command << ": " << sanitiseForSingleLine(message) << "\n";
    return code;
}

int printServerError(const QString& command, const QJsonObject& error)
{
    QTextStream err(stderr);
    err << programName() << " " << command << ": "
        << sanitiseForSingleLine(error.value(QLatin1String(PhosphorIpc::Field::Code)).toString()) << ": "
        << sanitiseForSingleLine(error.value(QLatin1String(PhosphorIpc::Field::Message)).toString());
    // Structured data that the server can add, for example the argument of
    // INVALID_ARG. As JSON, so that a script can read it.
    const QJsonObject detail = error.value(QLatin1String(PhosphorIpc::Field::Detail)).toObject();
    if (!detail.isEmpty()) {
        err << " (detail: " << jsonForTerminal(QJsonDocument(detail), QJsonDocument::Compact) << ")";
    }
    err << "\n";
    return ExitError;
}

bool isErrorFrame(const QJsonObject& frame)
{
    return frame.value(QLatin1String(PhosphorIpc::Field::Type)).toString()
        == QLatin1String(PhosphorIpc::ResponseType::Error);
}

bool splitDotted(const QString& word, QString* target, QString* name)
{
    const qsizetype dot = word.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0 || dot == word.size() - 1 || word.startsWith(QLatin1Char('-'))) {
        return false;
    }
    *target = word.left(dot);
    *name = word.mid(dot + 1);
    return true;
}

QString stripOption(QStringList& args, QLatin1StringView name, QLatin1StringView shortName, QLatin1StringView valueName,
                    QString* errorMessage)
{
    const QString withValue = name + QLatin1Char('=');
    QString resolved;
    for (int i = 0; i < args.size();) {
        const QString& a = args.at(i);
        if (a == QLatin1String("--")) {
            break;
        }
        if (a == name || (!shortName.isEmpty() && a == shortName)) {
            if (args.value(i + 1).isEmpty()) {
                // Dangling flag with no value, or with an empty one, such
                // as an unset variable of a script. Surface as a usage
                // error rather than leaving the bare flag in args
                // (where the subcommand handler would otherwise treat
                // it as a positional argument — schema would try to
                // query target "--socket", call would error on the
                // dot-form check, etc.).
                if (errorMessage) {
                    *errorMessage = QStringLiteral("'%1' requires a %2 argument").arg(a, valueName);
                }
                args.removeAt(i);
                return {};
            }
            resolved = args.at(i + 1);
            args.removeAt(i + 1);
            args.removeAt(i);
            continue;
        }
        if (a.startsWith(withValue)) {
            resolved = a.mid(withValue.size());
            args.removeAt(i);
            if (resolved.isEmpty()) {
                // `--socket=` with empty value: same usage-error
                // surface as the dangling-flag case above. Don't
                // silently fall through to the defaults — the user
                // expected the override to take effect.
                if (errorMessage) {
                    *errorMessage = QStringLiteral("'%1' requires a non-empty %2").arg(withValue, valueName);
                }
                return {};
            }
            continue;
        }
        ++i;
    }
    return resolved;
}

QString stripSocketFlag(QStringList& args, QString* errorMessage)
{
    return stripOption(args, QLatin1StringView("--socket"), QLatin1StringView("-s"), QLatin1StringView("path"),
                       errorMessage);
}

namespace {
QString& programNameOverride()
{
    static QString name;
    return name;
}
} // namespace

QString programName()
{
    const QString& name = programNameOverride();
    return name.isEmpty() ? QCoreApplication::applicationName() : name;
}

void setProgramName(const QString& name)
{
    programNameOverride() = name;
}

} // namespace PhosphorIpcCli
