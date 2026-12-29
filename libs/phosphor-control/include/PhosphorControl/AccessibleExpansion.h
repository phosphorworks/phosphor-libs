// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorcontrol_export.h"

#include <QObject>
#include <QPointer>
#include <QQmlProperty>

namespace PhosphorControl {

/// Gives the expandable and expanded states of a row to the accessibility
/// tree, on the Qt versions that have them.
///
/// Qt 6.12 added the attached properties `Accessible.expandable` and
/// `Accessible.expanded`. A QML file that assigns them does not load on Qt
/// 6.11, so the rows set them through this object. It finds the two
/// properties of the attached `Accessible` object of `target` when the item
/// is set. When this Qt does not have them, it does nothing and prints
/// nothing.
///
/// @code
/// AccessibleExpansion {
///     target: row
///     expandable: row.expandable
///     expanded: row.expanded
/// }
/// @endcode
class PHOSPHORCONTROL_EXPORT AccessibleExpansion : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject* target READ target WRITE setTarget NOTIFY targetChanged FINAL)
    Q_PROPERTY(bool expandable READ expandable WRITE setExpandable NOTIFY expandableChanged FINAL)
    Q_PROPERTY(bool expanded READ expanded WRITE setExpanded NOTIFY expandedChanged FINAL)
    /// True when this Qt has the two states and `target` is set.
    Q_PROPERTY(bool supported READ supported NOTIFY targetChanged FINAL)

public:
    explicit AccessibleExpansion(QObject* parent = nullptr);

    QObject* target() const;
    void setTarget(QObject* target);
    bool expandable() const;
    void setExpandable(bool expandable);
    bool expanded() const;
    void setExpanded(bool expanded);
    bool supported() const;

Q_SIGNALS:
    void targetChanged();
    void expandableChanged();
    void expandedChanged();

private:
    void apply();

    QPointer<QObject> m_target;
    QQmlProperty m_expandableProperty;
    QQmlProperty m_expandedProperty;
    bool m_expandable = false;
    bool m_expanded = false;
};

} // namespace PhosphorControl
