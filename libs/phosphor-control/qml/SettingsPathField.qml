// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import "PathHelpers.js" as Paths

/**
 * @brief A field for the path of a file or a folder, with a Browse button.
 *
 * The user types the path or selects it in the file dialog of the desktop.
 * The caller owns `value`, as for SettingsTextField. The field shows a path
 * that does not exist as it is, because the file can come later.
 */
RowLayout {
    id: root

    property string value
    //* @brief Select a folder, not a file.
    property bool folder: false
    //* @brief The filters of the file dialog, such as "Sounds (*.oga *.wav)".
    property list<string> nameFilters
    property string dialogTitle: root.folder ? qsTr("Select a folder") : qsTr("Select a file")
    property alias placeholderText: field.placeholderText
    //* @brief Screen-reader name of the field. The Browse button uses it too.
    property string accessibleName

    signal valueModified(string value)

    /// Opens the dialog in the folder of the present path.
    function browse() {
        dialogLoader.active = true;
        const dialog = dialogLoader.item as FileDialog ?? dialogLoader.item as FolderDialog;
        const start = Paths.toUrl(root.folder ? root.value : Paths.parentOf(root.value), StandardPaths.writableLocation(StandardPaths.HomeLocation));
        if (start.length > 0)
            dialog.currentFolder = start;
        dialog.open();
    }

    function _take(url) {
        const path = Paths.toPath(url);
        if (path.length > 0 && path !== root.value)
            root.valueModified(path);
    }

    // The back and forward inputs of the window wait while the dialog is
    // open. The release goes to the window that took the hold.
    property QtObject _heldWindow: null

    function _hold(held: bool): void {
        if (root._heldWindow)
            root._heldWindow.releaseHistoryInput(root);
        const w = root.Window.window;
        root._heldWindow = held && w && typeof w.holdHistoryInput === "function" ? w : null;
        if (root._heldWindow)
            root._heldWindow.holdHistoryInput(root);
    }

    spacing: 4
    Component.onDestruction: root._hold(false)

    SettingsTextField {
        id: field

        Layout.fillWidth: true
        accessibleName: root.accessibleName
        value: root.value
        onValueModified: newValue => root.valueModified(newValue)
    }

    Button {
        text: qsTr("Browse…")
        Accessible.name: root.accessibleName.length > 0 ? qsTr("Browse for %1", "%1 is the name of the setting").arg(root.accessibleName) : text
        onClicked: root.browse()
    }

    // Made at the first use: a page with many fields opens no dialog.
    Loader {
        id: dialogLoader

        active: false
        visible: false
        sourceComponent: root.folder ? folderDialog : fileDialog
    }

    Component {
        id: fileDialog

        FileDialog {
            objectName: "settingsPathDialog"
            title: root.dialogTitle
            nameFilters: root.nameFilters
            onVisibleChanged: root._hold(visible)
            onAccepted: root._take(selectedFile)
        }
    }

    Component {
        id: folderDialog

        FolderDialog {
            objectName: "settingsPathDialog"
            title: root.dialogTitle
            onVisibleChanged: root._hold(visible)
            onAccepted: root._take(selectedFolder)
        }
    }
}
