// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/FontFamilies.h"

#include <QFontDatabase>
#include <QGuiApplication>
#include <QVariantMap>

namespace PhosphorControl {

namespace {

QVariantMap entry(const QString& text, const QString& value)
{
    return {{QStringLiteral("text"), text}, {QStringLiteral("value"), value}};
}

} // namespace

FontFamilies::FontFamilies(QObject* parent)
    : QObject(parent)
{
    if (qGuiApp) {
        connect(qGuiApp, &QGuiApplication::fontDatabaseChanged, this, &FontFamilies::invalidate);
    }
}

bool FontFamilies::fixedWidthOnly() const
{
    return m_fixedWidthOnly;
}

void FontFamilies::setFixedWidthOnly(bool fixedWidthOnly)
{
    if (m_fixedWidthOnly == fixedWidthOnly) {
        return;
    }
    m_fixedWidthOnly = fixedWidthOnly;
    Q_EMIT fixedWidthOnlyChanged();
    invalidate();
}

QString FontFamilies::defaultText() const
{
    return m_defaultText;
}

void FontFamilies::setDefaultText(const QString& text)
{
    if (m_defaultText == text) {
        return;
    }
    m_defaultText = text;
    Q_EMIT defaultTextChanged();
    invalidate();
}

QString FontFamilies::storedValue() const
{
    return m_storedValue;
}

void FontFamilies::setStoredValue(const QString& family)
{
    if (m_storedValue == family) {
        return;
    }
    m_storedValue = family;
    Q_EMIT storedValueChanged();
    invalidate();
}

QVariantList FontFamilies::options() const
{
    if (m_options) {
        return *m_options;
    }
    QVariantList options;
    if (!m_defaultText.isEmpty()) {
        options.append(entry(m_defaultText, QString()));
    }
    bool listed = m_storedValue.isEmpty();
    // families() has a family of two foundries only as "Name [Foundry]".
    bool installed = qGuiApp && QFontDatabase::hasFamily(m_storedValue);
    QVariantList families;
    const QStringList names = qGuiApp ? QFontDatabase::families() : QStringList();
    for (const QString& name : names) {
        if (QFontDatabase::isPrivateFamily(name)) {
            continue;
        }
        // Qt finds a family without regard to case.
        installed = installed || name.compare(m_storedValue, Qt::CaseInsensitive) == 0;
        if (m_fixedWidthOnly && !QFontDatabase::isFixedPitch(name)) {
            continue;
        }
        listed = listed || name == m_storedValue;
        families.append(entry(name, name));
    }
    if (!listed) {
        options.append(entry(installed ? m_storedValue : tr("%1 (not installed)").arg(m_storedValue), m_storedValue));
    }
    options.append(families);
    m_options = options;
    return options;
}

void FontFamilies::invalidate()
{
    m_options.reset();
    Q_EMIT optionsChanged();
}

} // namespace PhosphorControl
