// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

/**
 * @brief A list of check boxes for a setting that holds several values.
 *
 * `model` has the possible values, as `{text, value}`. `values` has the
 * selected ones. The caller owns it, and valuesModified() gives the new list.
 * A new value goes to the end, and the others keep their order.
 *
 * With a `maximum`, the free boxes are disabled when that number is selected,
 * and a line below the list tells the count.
 *
 * A value that is not in the model keeps its place in the setting. It has a
 * box of its own with the text of the value, so the user can remove it.
 */
ColumnLayout {
    id: root

    property var model: []
    property var values: []
    //* @brief The largest number of selected values. 0 is no limit.
    property int maximum: 0
    //* @brief Screen-reader name of the group.
    property string accessibleName

    signal valuesModified(var values)

    readonly property bool _full: root.maximum > 0 && root.values.length >= root.maximum

    // The values that the model did not have at first. An entry stays while the
    // control exists, so that a box does not leave under the pointer and the
    // user can select it again.
    property var _unknown: []

    function _collectUnknown() {
        // While the control starts, a read can run this function again. So
        // _unknown is the last one.
        const values = new Set(Array.from(root.values));
        const modelValues = Array.from(root.model, entry => entry.value);
        const known = modelValues.concat(root._unknown.map(entry => entry.value));
        const added = Array.from(values).filter(value => !known.includes(value));
        if (added.length > 0)
            root._unknown = root._unknown.concat(added.map(value => ({
                        "text": String(value),
                        "value": value
                    })));
    }

    function _select(value, selected) {
        const next = Array.from(root.values).filter(other => other !== value);
        if (selected)
            next.push(value);
        root.valuesModified(next);
    }

    spacing: 4
    Accessible.role: Accessible.Grouping
    Accessible.name: root.accessibleName
    Accessible.description: root.maximum > 0 ? count.text : ""
    Component.onCompleted: root._collectUnknown()
    onValuesChanged: root._collectUnknown()
    onModelChanged: root._collectUnknown()

    Repeater {
        model: {
            const known = Array.from(root.model);
            return known.concat(root._unknown.filter(entry => !known.some(other => other.value === entry.value)));
        }

        delegate: CheckBox {
            id: box

            required property var modelData
            readonly property bool selected: Array.from(root.values).includes(modelData.value)

            Layout.fillWidth: true
            text: modelData.text
            enabled: selected || !root._full
            checked: selected
            Accessible.name: modelData.text
            onToggled: {
                root._select(modelData.value, checked);
                // A click replaces the binding. The box shows what the caller
                // stored, also when it refused the change.
                if (box)
                    checked = Qt.binding(() => box.selected);
            }

            // The text can come from the settings file. The desktop style
            // reads "&" and markup in it.
            Binding {
                target: box.contentItem
                property: "textFormat"
                value: Text.PlainText
            }
            Binding {
                target: box.contentItem
                property: "text"
                value: box.modelData.text
            }
        }
    }

    Label {
        id: count

        Layout.fillWidth: true
        visible: root.maximum > 0
        text: qsTr("%1 of %2 selected", "%1 is a count, %2 the largest count").arg(root.values.length).arg(root.maximum)
        wrapMode: Text.Wrap
        // The group has it as its description.
        Accessible.ignored: true
    }
}
