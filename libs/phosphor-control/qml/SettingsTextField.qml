// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

import QtQuick
import QtQuick.Controls

/**
 * @brief A text field for one setting.
 *
 * The caller owns `value`: the field shows it and emits valueModified() for
 * each edit, so no typed text waits outside the staged settings when the user
 * selects Apply. The field never writes `value`, so the binding of the caller
 * stays, and a reset or a change of the file shows at once.
 *
 * A text that the `validator` refuses emits nothing. When the field loses the
 * focus, it shows `value` again, also when the caller refused the edit.
 *
 * Usage:
 *   SettingsTextField {
 *       width: gridUnit * 14
 *       accessibleName: qsTr("Pager")
 *       placeholderText: qsTr("Default of the account")
 *       value: root.controller.values.pager
 *       onValueModified: newValue => root.controller.values.pager = newValue
 *   }
 */
TextField {
    id: root

    property string value
    //* @brief Screen-reader name. The title of the row, usually.
    property string accessibleName

    signal valueModified(string value)

    function _showValue() {
        if (root.text !== root.value)
            root.text = root.value;
    }

    // Follows the text size. A SettingsRow gives a control its implicit width.
    implicitWidth: metrics.averageCharacterWidth * 28 + leftPadding + rightPadding
    Accessible.name: root.accessibleName.length > 0 ? root.accessibleName : root.placeholderText
    Component.onCompleted: root._showValue()
    onValueChanged: root._showValue()
    onTextEdited: {
        if (root.acceptableInput && root.text !== root.value)
            root.valueModified(root.text);
    }
    onActiveFocusChanged: {
        if (!root.activeFocus)
            root._showValue();
    }

    FontMetrics {
        id: metrics

        font: root.font
    }
}
