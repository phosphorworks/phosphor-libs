// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/PageToggle.h"

namespace PhosphorControl {

PageToggle::PageToggle(QObject* parent)
    : QObject(parent)
{
}

PageToggle::~PageToggle() = default;

bool PageToggle::isChecked() const
{
    return m_checked;
}

void PageToggle::setChecked(bool checked)
{
    if (m_checked == checked) {
        return;
    }
    m_checked = checked;
    Q_EMIT checkedChanged();
}

bool PageToggle::isEnabled() const
{
    return m_enabled;
}

void PageToggle::setEnabled(bool enabled)
{
    if (m_enabled == enabled) {
        return;
    }
    m_enabled = enabled;
    Q_EMIT enabledChanged();
}

QString PageToggle::toolTip() const
{
    return m_toolTip;
}

void PageToggle::setToolTip(const QString& toolTip)
{
    if (m_toolTip == toolTip) {
        return;
    }
    m_toolTip = toolTip;
    Q_EMIT toolTipChanged();
}

QString PageToggle::accessibleName() const
{
    return m_accessibleName;
}

void PageToggle::setAccessibleName(const QString& accessibleName)
{
    if (m_accessibleName == accessibleName) {
        return;
    }
    m_accessibleName = accessibleName;
    Q_EMIT accessibleNameChanged();
}

QString PageToggle::uncheckConfirmation() const
{
    return m_uncheckConfirmation;
}

void PageToggle::setUncheckConfirmation(const QString& text)
{
    if (m_uncheckConfirmation == text) {
        return;
    }
    m_uncheckConfirmation = text;
    Q_EMIT uncheckConfirmationChanged();
}

QString PageToggle::uncheckConfirmationAction() const
{
    return m_uncheckConfirmationAction;
}

void PageToggle::setUncheckConfirmationAction(const QString& text)
{
    if (m_uncheckConfirmationAction == text) {
        return;
    }
    m_uncheckConfirmationAction = text;
    Q_EMIT uncheckConfirmationActionChanged();
}

void PageToggle::requestChecked(bool checked)
{
    Q_EMIT checkedRequested(checked);
}

} // namespace PhosphorControl
