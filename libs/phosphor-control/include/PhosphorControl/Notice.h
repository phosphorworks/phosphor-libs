// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "phosphorcontrol_export.h"

#include <QObject>
#include <QString>

namespace PhosphorControl {

/// A message that stays on screen while its text is not empty, for a state
/// such as "the config file cannot be read". The object that owns it sets the
/// text when the state starts and clears it when the state ends. The chrome
/// binds to the properties, so a change shows at once.
///
/// Two places show one:
/// - a notice (ApplicationController::addNotice, ModuleContext::registerNotice):
///   SettingsAppWindow shows a banner above the page with the text, the
///   detail on a second line, and the color of the severity.
/// - an unsaved changes message (ApplicationController::addUnsavedChangesMessage,
///   ModuleContext::setUnsavedChangesMessage): UnsavedChangesFooter shows the
///   text in place of "Unsaved changes" while there are unsaved changes. It
///   reads only the text.
///
/// A notice with an empty text shows nothing, which is its default.
class PHOSPHORCONTROL_EXPORT Notice : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString text READ text WRITE setText NOTIFY textChanged)
    Q_PROPERTY(QString detail READ detail WRITE setDetail NOTIFY detailChanged)
    Q_PROPERTY(PhosphorControl::Notice::Severity severity READ severity WRITE setSeverity NOTIFY severityChanged)
    Q_PROPERTY(QString displayText READ displayText NOTIFY displayTextChanged)

public:
    enum class Severity : quint8 {
        Information,
        Warning,
        Error,
    };
    Q_ENUM(Severity)

    explicit Notice(QObject* parent = nullptr);
    ~Notice() override;

    /// The message, translated. Empty hides it. Default: empty.
    [[nodiscard]] QString text() const;
    void setText(const QString& text);
    /// More about the message, translated, such as what to do. The banner
    /// shows it under the text. Default: empty.
    [[nodiscard]] QString detail() const;
    void setDetail(const QString& detail);
    /// Default: Information.
    [[nodiscard]] Severity severity() const;
    void setSeverity(Severity severity);
    /// The text and the detail as escaped rich text for the banner. A path
    /// or a parser message that holds `<` shows as it is. A line break
    /// joins them, and a line break in either part shows as one. It starts
    /// with `<qt>`, so a label that detects the format reads it as rich text.
    /// Empty when the text is empty.
    [[nodiscard]] QString displayText() const;

Q_SIGNALS:
    void textChanged();
    void detailChanged();
    void severityChanged();
    void displayTextChanged();

private:
    QString m_text;
    QString m_detail;
    Severity m_severity = Severity::Information;
};

} // namespace PhosphorControl
