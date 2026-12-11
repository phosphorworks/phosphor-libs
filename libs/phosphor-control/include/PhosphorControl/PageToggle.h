// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "phosphorcontrol_export.h"

#include <QObject>
#include <QString>

namespace PhosphorControl {

/// A switch on the sidebar row of one page, for example the enable switch of
/// the feature that the page and its children set up. A group page can have
/// one too.
///
/// The owner sets checked, enabled and the texts. The switch never changes
/// checked itself: when the user flips it, the switch calls requestChecked()
/// with the new value, which emits checkedRequested(). The owner then stages
/// the change in its own domain and sets checked, or leaves checked as it is
/// to refuse. So the switch always shows the value of the owner.
///
/// A page gets one through ApplicationController::setPageToggle, or
/// ModuleContext::setPageToggle for a module. A page with none has no switch.
///
/// While the sidebar shows the children of a page, and the switch of that
/// page goes off, the sidebar goes back up one level.
class PHOSPHORCONTROL_EXPORT PageToggle : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool checked READ isChecked WRITE setChecked NOTIFY checkedChanged)
    Q_PROPERTY(bool enabled READ isEnabled WRITE setEnabled NOTIFY enabledChanged)
    Q_PROPERTY(QString toolTip READ toolTip WRITE setToolTip NOTIFY toolTipChanged)
    Q_PROPERTY(QString accessibleName READ accessibleName WRITE setAccessibleName NOTIFY accessibleNameChanged)
    Q_PROPERTY(QString uncheckConfirmation READ uncheckConfirmation WRITE setUncheckConfirmation NOTIFY
                   uncheckConfirmationChanged)
    Q_PROPERTY(QString uncheckConfirmationAction READ uncheckConfirmationAction WRITE setUncheckConfirmationAction
                   NOTIFY uncheckConfirmationActionChanged)

public:
    explicit PageToggle(QObject* parent = nullptr);
    ~PageToggle() override;

    /// Default: false.
    [[nodiscard]] bool isChecked() const;
    void setChecked(bool checked);
    /// False makes the switch gray, and the user cannot flip it. Default: true.
    [[nodiscard]] bool isEnabled() const;
    void setEnabled(bool enabled);
    /// Shown while the pointer is on the switch, translated. Empty shows no
    /// tool tip. Default: empty.
    [[nodiscard]] QString toolTip() const;
    void setToolTip(const QString& toolTip);
    /// What a screen reader says for the switch, translated, for example
    /// "Enable Snapping". Empty uses the title of the row. Default: empty.
    [[nodiscard]] QString accessibleName() const;
    void setAccessibleName(const QString& accessibleName);
    /// When not empty, the sidebar asks the user to confirm with this text,
    /// translated, before it calls requestChecked(false), for example when
    /// turning the feature off discards unsaved changes. Turning the switch
    /// on never asks. Default: empty.
    [[nodiscard]] QString uncheckConfirmation() const;
    void setUncheckConfirmation(const QString& text);
    /// The title of that confirmation and the text of its button that turns
    /// the switch off, translated, for example "Discard and Turn Off". Empty
    /// uses "Turn Off". Default: empty.
    [[nodiscard]] QString uncheckConfirmationAction() const;
    void setUncheckConfirmationAction(const QString& text);

    /// The user flipped the switch to @p checked. Emits checkedRequested. The
    /// sidebar calls it, and so can a keyboard shortcut of the owner.
    Q_INVOKABLE void requestChecked(bool checked);

Q_SIGNALS:
    void checkedChanged();
    void enabledChanged();
    void toolTipChanged();
    void accessibleNameChanged();
    void uncheckConfirmationChanged();
    void uncheckConfirmationActionChanged();
    /// The user asked for @p checked. Connect the owner's staging to it.
    void checkedRequested(bool checked);

private:
    QString m_toolTip;
    QString m_accessibleName;
    QString m_uncheckConfirmation;
    QString m_uncheckConfirmationAction;
    bool m_checked = false;
    bool m_enabled = true;
};

} // namespace PhosphorControl
