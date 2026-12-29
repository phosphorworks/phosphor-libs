// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include "phosphorcontrol_export.h"

#include <QObject>
#include <QString>
#include <QVariantList>

#include <optional>

namespace PhosphorControl {

/// The font families of the computer, as the model of a WideComboBox.
///
/// `options` has one entry for each family, `{text, value}`. The value is the
/// name of the family. A `storedValue` that is not in the list gets an entry
/// of its own, so the list shows what the settings file says and never
/// another font in its place.
///
/// @code
/// FontFamilies {
///     id: fonts
///     fixedWidthOnly: true
///     defaultText: qsTr("Same as desktop")
///     storedValue: root.controller.values.family
/// }
/// WideComboBox {
///     textRole: "text"
///     valueRole: "value"
///     model: fonts.options
///     storedValue: root.controller.values.family
///     onActivated: root.controller.values.family = currentValue
/// }
/// @endcode
class PHOSPHORCONTROL_EXPORT FontFamilies : public QObject
{
    Q_OBJECT
    /// Only the families whose characters all have the same width.
    Q_PROPERTY(bool fixedWidthOnly READ fixedWidthOnly WRITE setFixedWidthOnly NOTIFY fixedWidthOnlyChanged FINAL)
    /// The text of a first entry with an empty value, for a setting whose
    /// empty value selects a default font. Empty: no such entry.
    Q_PROPERTY(QString defaultText READ defaultText WRITE setDefaultText NOTIFY defaultTextChanged FINAL)
    /// The family that the setting has now.
    Q_PROPERTY(QString storedValue READ storedValue WRITE setStoredValue NOTIFY storedValueChanged FINAL)
    /// The entries, sorted by name. They follow the installed fonts.
    Q_PROPERTY(QVariantList options READ options NOTIFY optionsChanged FINAL)

public:
    explicit FontFamilies(QObject* parent = nullptr);

    [[nodiscard]] bool fixedWidthOnly() const;
    void setFixedWidthOnly(bool fixedWidthOnly);
    [[nodiscard]] QString defaultText() const;
    void setDefaultText(const QString& text);
    [[nodiscard]] QString storedValue() const;
    void setStoredValue(const QString& family);
    [[nodiscard]] QVariantList options() const;

Q_SIGNALS:
    void fixedWidthOnlyChanged();
    void defaultTextChanged();
    void storedValueChanged();
    void optionsChanged();

private:
    void invalidate();

    QString m_defaultText;
    QString m_storedValue;
    bool m_fixedWidthOnly = false;
    /// The entries, made at the first read after a change.
    mutable std::optional<QVariantList> m_options;
};

} // namespace PhosphorControl
