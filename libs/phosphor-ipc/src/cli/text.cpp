// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "text.h"

#include <QChar>
#include <QLatin1Char>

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

} // namespace PhosphorIpcCli
