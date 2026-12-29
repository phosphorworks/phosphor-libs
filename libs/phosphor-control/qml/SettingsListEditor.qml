// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

/**
 * @brief A list that the user adds to, changes and removes from.
 *
 * With one column, `items` is a list of texts. With `twoColumns`, it is a list
 * of objects, and `nameRole` and `valueRole` name the fields of the columns.
 * The other fields of an object stay as they are.
 *
 * The caller owns `items`. Each edit emits itemsModified() with the new list,
 * so no typed text waits outside the staged settings. The caller stores the
 * list in the handler, and can give it back in another order, as a map does. A row with no name, and
 * a second row with the same name, is not in that list, and a line below the
 * row says so.
 *
 * `valueDelegate` replaces the text field of the second column, for example
 * with a WideComboBox. It reads `parent.rowItem` (the object of the row) and
 * `parent.accessibleValueName`, and calls `parent.setRowValue(value)`. New
 * rows start with `newValue`.
 */
FocusScope {
    id: root

    property var items: []
    property bool twoColumns: false
    property string nameRole: "name"
    property string valueRole: "value"
    //* @brief What the columns hold. The hint of an empty field, and its name
    //* for a screen reader.
    property string nameText: qsTr("Name")
    property string valueText: qsTr("Value")
    property string addText: qsTr("Add")
    property var newValue: ""
    property Component valueDelegate: null
    //* @brief Screen-reader name of the list.
    property string accessibleName

    signal itemsModified(var items)

    // The item of each row, by the key of the row. The view has only the keys,
    // so an edit of an item does not make its row again and the focus stays.
    property var _items: ({})
    property int _nextKey: 0
    // The keys of the rows that had content. A new, empty row needs no message.
    property var _used: ({})
    // The list that the caller has, as texts. After an edit that the caller
    // refused, the list that it did not take.
    property var _known: []
    property bool _emitting: false
    // Counts the edits, for the bindings that read _items.
    property int _revision: 0

    function _nameOf(item): string {
        return String((root.twoColumns ? item[root.nameRole] : item) ?? "");
    }

    // Why the row at index is not in the list that the caller gets.
    function _problemOf(index: int, revision: int): string {
        if (index < 0 || index >= rows.count)
            return "";
        const key = rows.get(index).key;
        const name = root._nameOf(root._items[key]);
        if (name.length === 0) {
            if (!root._used[key])
                return "";
            return root.twoColumns ? qsTr("This row is not saved, because its first field is empty.") : qsTr("This row is not saved, because it is empty.");
        }
        for (let i = 0; i < index; ++i) {
            if (root._nameOf(root._items[rows.get(i).key]) === name)
                return qsTr("This row is not saved, because “%1” is in the list already.").arg(name);
        }
        return "";
    }

    function _collect() {
        const names = new Set();
        const list = [];
        for (let i = 0; i < rows.count; ++i) {
            const item = root._items[rows.get(i).key];
            const name = root._nameOf(item);
            if (name.length === 0 || names.has(name))
                continue;
            names.add(name);
            list.push(item);
        }
        return list;
    }

    // One text for each item, with the fields of an object in a fixed order.
    function _texts(list) {
        const sorted = value => {
            if (value === null || typeof value !== "object")
                return value;
            if (Array.isArray(value))
                return value.map(sorted);
            const copy = {};
            for (const key of Object.keys(value).sort())
                copy[key] = sorted(value[key]);
            return copy;
        };
        return Array.from(list, item => JSON.stringify(sorted(item)));
    }

    // Shows `items` when the caller has another list than the known one.
    function _showItems() {
        const wanted = root._texts(root.items);
        if (root._known.join("\n") === wanted.join("\n"))
            return;
        rows.clear();
        root._items = {};
        root._used = {};
        for (const item of Array.from(root.items)) {
            root._used[root._nextKey] = true;
            root._append(item);
        }
        root._known = wanted;
        ++root._revision;
    }

    function _emit() {
        const list = root._collect();
        root._known = root._texts(list);
        root._emitting = true;
        root.itemsModified(list);
        root._emitting = false;
        // The rows must not move while the user edits, so they keep their order
        // when the caller gives the same items back in another one.
        const stored = root._texts(root.items);
        if (Array.from(stored).sort().join("\n") === Array.from(root._known).sort().join("\n"))
            root._known = stored;
    }

    function _append(item) {
        const key = root._nextKey++;
        root._items[key] = item;
        rows.append({
            "key": key
        });
    }

    function _change(key: int, role: string, value) {
        const item = root._items[key];
        root._items[key] = root.twoColumns ? Object.assign({}, item, {
            [role]: value
        }) : value;
        root._used[key] = true;
        ++root._revision;
        root._emit();
    }

    function _add() {
        // One empty row at a time: a second one adds nothing.
        const last = rows.count > 0 ? root._items[rows.get(rows.count - 1).key] : null;
        if (last === null || root._nameOf(last).length > 0)
            root._append(root.twoColumns ? {
                [root.nameRole]: "",
                [root.valueRole]: root.newValue
            } : "");
        ++root._revision;
        view.itemAt(rows.count - 1).focusName();
    }

    function _remove(index: int) {
        const key = rows.get(index).key;
        // The focus goes to the row that takes the place, or to Add.
        const next = view.itemAt(index + 1) ?? view.itemAt(index - 1);
        if (next)
            next.focusRemove();
        else
            addButton.forceActiveFocus(Qt.OtherFocusReason);
        rows.remove(index);
        delete root._items[key];
        ++root._revision;
        // The row can be one that the caller does not have.
        if (root._texts(root._collect()).join("\n") !== root._known.join("\n"))
            root._emit();
    }

    implicitWidth: Math.max(column.implicitWidth, metrics.averageCharacterWidth * (root.twoColumns ? 56 : 32))
    implicitHeight: column.implicitHeight
    Accessible.role: Accessible.List
    Accessible.name: root.accessibleName
    Component.onCompleted: root._showItems()
    onItemsChanged: {
        if (!root._emitting)
            root._showItems();
    }
    // An edit that the caller refused. A menu or another window takes the
    // focus too, so rows that the caller has stay as they are.
    onActiveFocusChanged: {
        if (!root.activeFocus)
            root._showItems();
    }

    FontMetrics {
        id: metrics
    }

    ListModel {
        id: rows
    }

    ColumnLayout {
        id: column

        anchors.left: parent.left
        anchors.right: parent.right
        spacing: 4

        Repeater {
            id: view

            model: rows

            delegate: ColumnLayout {
                id: row

                required property int index
                required property int key
                readonly property var item: {
                    root._revision;
                    return root._items[row.key] ?? "";
                }
                readonly property string name: root._nameOf(row.item)
                readonly property string problem: root._problemOf(row.index, root._revision)

                function focusName() {
                    nameField.forceActiveFocus(Qt.OtherFocusReason);
                }

                function focusRemove() {
                    removeButton.forceActiveFocus(Qt.OtherFocusReason);
                }

                Layout.fillWidth: true
                spacing: 4
                Accessible.role: Accessible.ListItem
                Accessible.name: row.name

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 4

                    SettingsTextField {
                        id: nameField

                        Layout.fillWidth: true
                        // Both columns share the width.
                        Layout.preferredWidth: 1
                        placeholderText: root.nameText
                        accessibleName: root.nameText
                        Accessible.description: row.problem
                        value: row.name
                        onValueModified: newValue => root._change(row.key, root.nameRole, newValue)
                    }

                    SettingsTextField {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        visible: root.twoColumns && root.valueDelegate === null
                        placeholderText: root.valueText
                        accessibleName: row.name.length > 0 ? qsTr("%1 of %2", "%1 is the name of a column, %2 the name of the row").arg(root.valueText).arg(row.name) : root.valueText
                        value: visible ? String(row.item[root.valueRole] ?? "") : ""
                        onValueModified: newValue => root._change(row.key, root.valueRole, newValue)
                    }

                    Loader {
                        readonly property var rowItem: row.item
                        readonly property string accessibleValueName: row.name.length > 0 ? qsTr("%1 of %2", "%1 is the name of a column, %2 the name of the row").arg(root.valueText).arg(row.name) : root.valueText

                        function setRowValue(value) {
                            root._change(row.key, root.valueRole, value);
                        }

                        active: root.twoColumns && root.valueDelegate !== null
                        visible: active
                        sourceComponent: root.valueDelegate
                    }

                    ToolButton {
                        id: removeButton

                        icon.name: "edit-delete"
                        Accessible.name: row.name.length > 0 ? qsTr("Remove %1").arg(row.name) : qsTr("Remove this row")
                        ToolTip.text: qsTr("Remove")
                        ToolTip.visible: hovered
                        ToolTip.delay: Application.styleHints.mousePressAndHoldInterval
                        onClicked: root._remove(row.index)
                    }
                }

                Label {
                    Layout.fillWidth: true
                    visible: row.problem.length > 0
                    text: row.problem
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    // The field of the name has it as its description.
                    Accessible.ignored: true
                }
            }
        }

        Button {
            id: addButton

            icon.name: "list-add"
            text: root.addText
            onClicked: root._add()
        }
    }
}
