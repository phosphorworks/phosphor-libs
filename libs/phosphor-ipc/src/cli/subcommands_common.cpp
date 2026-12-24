// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "subcommands.h"

#include <PhosphorIpc/IpcProtocol.h>

#include <QByteArray>
#include <QChar>
#include <QCoreApplication>
#include <QJsonValue>
#include <QLatin1String>
#include <QLatin1StringView>
#include <QTextStream>

namespace PhosphorIpcCli {

namespace {
// ESC and the rest of 0x00-0x1F, DEL, and 0x80-0x9F: a terminal can take
// 0x9B as the start of a sequence, as it takes ESC [.
bool isControl(ushort u)
{
    return u < 0x20 || (u >= 0x7F && u <= 0x9F);
}

// Common control-byte escape shared by both sanitizers. Returns
// `\xNN` for any input that should be escaped; the caller decides
// whether to escape a given QChar.
QString escapeControl(ushort u)
{
    return QStringLiteral("\\x%1").arg(u, 2, 16, QLatin1Char('0'));
}
} // namespace

QString sanitiseForTerminal(const QString& s)
{
    QString out;
    out.reserve(s.size());
    for (const QChar c : s) {
        const ushort u = c.unicode();
        // Pass through '\t' and '\n' verbatim, those are
        // structurally meaningful for textual output (tab columns,
        // newlines between lines). Escape every other control character
        // as a visible `\xNN` literal.
        if (u == 0x09 || u == 0x0A) {
            out.append(c);
        } else if (isControl(u)) {
            out.append(escapeControl(u));
        } else {
            out.append(c);
        }
    }
    return out;
}

QString sanitiseForSingleLine(const QString& s)
{
    QString out;
    out.reserve(s.size());
    for (const QChar c : s) {
        const ushort u = c.unicode();
        // Strict variant: escape every control character INCLUDING
        // tab, newline, and carriage return so a server-supplied
        // string can't visually break out of the surrounding
        // single-line diagnostic frame on stderr.
        if (isControl(u)) {
            out.append(escapeControl(u));
        } else {
            out.append(c);
        }
    }
    return out;
}

QString jsonForTerminal(const QJsonDocument& json, QJsonDocument::JsonFormat format)
{
    const QString text = QString::fromUtf8(json.toJson(format));
    QString out;
    out.reserve(text.size());
    for (const QChar c : text) {
        // Only a string of the JSON can hold one of them.
        if (c.unicode() >= 0x7F && c.unicode() <= 0x9F) {
            out.append(QStringLiteral("\\u%1").arg(uint(c.unicode()), 4, 16, QLatin1Char('0')));
        } else {
            out.append(c);
        }
    }
    return out;
}

int failUsage(const QString& command, const QString& message)
{
    QTextStream(stderr) << programName() << (command.isEmpty() ? QString() : QLatin1Char(' ') + command) << ": "
                        << sanitiseForSingleLine(message) << "\n";
    return ExitUsage;
}

int failClient(const QString& command, const Client& client)
{
    QTextStream(stderr) << programName() << " " << command << ": " << sanitiseForSingleLine(client.errorMessage())
                        << "\n";
    switch (client.failure()) {
    case Client::Failure::NotConnected:
        return ExitNoConnection;
    case Client::Failure::TimedOut:
        return ExitTimeout;
    case Client::Failure::ConnectionLost:
        break;
    }
    return ExitError;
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

namespace {
// Strips every `<name> VALUE` / `<name>=VALUE` (and `<shortName> VALUE`
// when it is set) before a `--` from `args` and returns the last value, or empty when
// the option is not there. `valueName` names the value in the errors.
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
            if (i + 1 >= args.size()) {
                // Dangling flag with no value. Surface as a usage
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
} // namespace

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
