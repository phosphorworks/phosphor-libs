// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/AccessibleExpansion.h"

#include <QQmlContext>
#include <QQmlEngine>

namespace PhosphorControl {

AccessibleExpansion::AccessibleExpansion(QObject* parent)
    : QObject(parent)
{
}

QObject* AccessibleExpansion::target() const
{
    return m_target.data();
}

void AccessibleExpansion::setTarget(QObject* target)
{
    if (m_target == target) {
        return;
    }
    m_target = target;
    m_expandableProperty = QQmlProperty();
    m_expandedProperty = QQmlProperty();
    if (target != nullptr) {
        // The context of this object has the imports of the file that
        // declares it, so "Accessible" resolves to the attached type of
        // QtQuick there. On a Qt without the two states, the properties are
        // not valid and nothing is written.
        QQmlContext* context = qmlContext(this);
        m_expandableProperty = QQmlProperty(target, QStringLiteral("Accessible.expandable"), context);
        m_expandedProperty = QQmlProperty(target, QStringLiteral("Accessible.expanded"), context);
    }
    apply();
    Q_EMIT targetChanged();
}

bool AccessibleExpansion::expandable() const
{
    return m_expandable;
}

void AccessibleExpansion::setExpandable(bool expandable)
{
    if (m_expandable == expandable) {
        return;
    }
    m_expandable = expandable;
    apply();
    Q_EMIT expandableChanged();
}

bool AccessibleExpansion::expanded() const
{
    return m_expanded;
}

void AccessibleExpansion::setExpanded(bool expanded)
{
    if (m_expanded == expanded) {
        return;
    }
    m_expanded = expanded;
    apply();
    Q_EMIT expandedChanged();
}

bool AccessibleExpansion::supported() const
{
    return m_expandableProperty.isValid() && m_expandedProperty.isValid();
}

void AccessibleExpansion::apply()
{
    if (!supported()) {
        return;
    }
    m_expandableProperty.write(m_expandable);
    m_expandedProperty.write(m_expandable && m_expanded);
}

} // namespace PhosphorControl
