// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QList>
#include <QString>

namespace PhosphorIpcCli {

struct ProsePart
{
    QString text;
    bool isCode = false;
};

// Splits "use `--quiet` here" into text and code. A backtick without a second
// one, and two backticks with nothing between them, are text.
[[nodiscard]] inline QList<ProsePart> splitProse(const QString& prose)
{
    QList<ProsePart> parts;
    QString text;
    qsizetype at = 0;
    while (at < prose.size()) {
        const qsizetype open = prose.indexOf(QLatin1Char('`'), at);
        const qsizetype close = open < 0 ? -1 : prose.indexOf(QLatin1Char('`'), open + 1);
        if (close < 0) {
            text += prose.sliced(at);
            break;
        }
        text += prose.sliced(at, open - at);
        if (close == open + 1) {
            text += QLatin1String("``");
        } else {
            if (!text.isEmpty()) {
                parts.append({text, false});
                text.clear();
            }
            parts.append({prose.sliced(open + 1, close - open - 1), true});
        }
        at = close + 1;
    }
    if (!text.isEmpty()) {
        parts.append({text, false});
    }
    return parts;
}

} // namespace PhosphorIpcCli
