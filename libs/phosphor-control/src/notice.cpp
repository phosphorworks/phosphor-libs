// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/Notice.h"

namespace PhosphorControl {

Notice::Notice(QObject* parent)
    : QObject(parent)
{
}

Notice::~Notice() = default;

QString Notice::text() const
{
    return m_text;
}

void Notice::setText(const QString& text)
{
    if (m_text == text) {
        return;
    }
    m_text = text;
    Q_EMIT textChanged();
    Q_EMIT displayTextChanged();
}

QString Notice::detail() const
{
    return m_detail;
}

void Notice::setDetail(const QString& detail)
{
    if (m_detail == detail) {
        return;
    }
    m_detail = detail;
    Q_EMIT detailChanged();
    // The display text shows no detail without a text.
    if (!m_text.isEmpty()) {
        Q_EMIT displayTextChanged();
    }
}

Notice::Severity Notice::severity() const
{
    return m_severity;
}

void Notice::setSeverity(Severity severity)
{
    if (m_severity == severity) {
        return;
    }
    m_severity = severity;
    Q_EMIT severityChanged();
}

QString Notice::displayText() const
{
    if (m_text.isEmpty()) {
        return QString();
    }
    const auto escaped = [](const QString& part) {
        return part.toHtmlEscaped().replace(QLatin1Char('\n'), QLatin1String("<br/>"));
    };
    QString display = QLatin1String("<qt>") + escaped(m_text);
    if (!m_detail.isEmpty()) {
        display += QLatin1String("<br/>") + escaped(m_detail);
    }
    return display + QLatin1String("</qt>");
}

} // namespace PhosphorControl
