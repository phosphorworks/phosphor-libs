// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami
import "SearchAnchorHelpers.js" as SearchAnchors

/**
 * @brief Two-line setting row with title, description, and a right-aligned control.
 *
 * The default children of this item become the right-side control widget.
 *
 * SIZING: that control slot is a plain `Row` POSITIONER, not a `RowLayout`, so
 * `Layout.*` attached properties on a default child are silently ignored. A
 * `Layout.fillWidth` or `Layout.preferredWidth` here does nothing and the
 * control renders at its implicit width. Give the child an explicit `width` in
 * `Kirigami.Units.gridUnit` multiples instead. (Wrapping the child in your own
 * `RowLayout` makes `Layout.*` work again for ITS children.) The slot always
 * has the width of the control, and the title and the description get the
 * rest of the row.
 *
 * Usage:
 *   SettingsRow {
 *       title: qsTr("Resolution")
 *       description: qsTr("Resolution and refresh rate")
 *       ComboBox {
 *           width: Kirigami.Units.gridUnit * 12
 *           model: ["1080p", "1440p", "4K"]
 *       }
 *   }
 */
Item {
    id: root

    // ── Public API ──────────────────────────────────────────────────────
    property string title: ""
    property string description: ""
    /// Deep-link reveal anchor id for this row. Empty = not addressable.
    /// See SettingsFlickable.revealAnchor.
    property string searchAnchor: ""
    /// When true this row belongs to advanced mode only: it collapses out of
    /// the layout while the settings app is in simple mode. Declared here so
    /// the gate composes with the enabled-collapse default below instead of
    /// consumers replacing `visible:` by hand (which silently drops the
    /// enabled gate). Pair with `enabled:` for rows that ALSO have an
    /// applicability condition (e.g. only meaningful while borders are on).
    property bool advancedOnly: false
    /// Whether the settings app is in advanced mode. The host binds it from
    /// its own view state wherever it sets advancedOnly, so the component
    /// reads no context property.
    property bool advancedMode: false
    default property alias content: controlContainer.data

    // A disabled row is hidden rather than shown super-dimmed: when a setting
    // can't apply in the current state there's nothing actionable in it, so it
    // collapses out of the layout instead of leaving dead, grayed space. This
    // tracks `enabled` directly, so a row disabled by an ancestor (e.g. a
    // card-level master toggle) hides too. The advancedOnly tier folds in
    // multiplicatively. Consumers that set their own `visible` binding
    // override BOTH gates (those rows manage their own show/hide).
    visible: enabled && (!advancedOnly || advancedMode)

    Layout.fillWidth: true
    implicitWidth: rowLayout.implicitWidth
    implicitHeight: rowLayout.implicitHeight
    Accessible.name: root.title
    Accessible.description: root.description
    Accessible.role: Accessible.Row

    Component.onCompleted: {
        if (root.searchAnchor.length > 0)
            Qt.callLater(root._registerSearchAnchor);
    }
    Component.onDestruction: {
        if (root.searchAnchor.length > 0)
            root._unregisterSearchAnchor();
    }

    // Register this row's reveal anchor with the hosting page, resolving the
    // page + collapsible card via the shared walk-up helpers. Deferred via
    // callLater because SettingsCard reparents its contentItem, so the parent
    // chain to the page is only complete after construction settles.
    // The page that this row registered its anchor with. The row unregisters
    // from the same page, also when it is out of the tree by then. A typed
    // property, so it reads null once that page is gone.
    property Item _anchorRegistry: null
    property string _registeredAnchor: ""

    function _registerSearchAnchor() {
        if (root._anchorRegistry !== null)
            return;
        var pg = SearchAnchors.pageFor(root);
        if (pg) {
            pg.registerSearchAnchor(root.searchAnchor, root);
            root._anchorRegistry = pg;
            root._registeredAnchor = root.searchAnchor;
        }
    }
    function _unregisterSearchAnchor() {
        if (root._anchorRegistry !== null && typeof root._anchorRegistry.unregisterSearchAnchor === "function")
            root._anchorRegistry.unregisterSearchAnchor(root._registeredAnchor, root);
        root._anchorRegistry = null;
        root._registeredAnchor = "";
    }

    RowLayout {
        id: rowLayout

        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Kirigami.Units.largeSpacing
        anchors.rightMargin: Kirigami.Units.largeSpacing
        spacing: Kirigami.Units.largeSpacing

        // Left side: title + description
        ColumnLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: Kirigami.Units.gridUnit * 10
            spacing: Kirigami.Units.smallSpacing / 2

            Label {
                id: titleLabel

                text: root.title
                textFormat: Text.PlainText
                Layout.fillWidth: true
                elide: Text.ElideRight
            }

            T.Label {
                text: root.description
                textFormat: Text.PlainText
                Layout.fillWidth: true
                // Use an unstyled T.Label with a fresh Qt.font() so the size
                // never collides with a style's pixelSize or pointSize binding.
                // Family, weight and slant follow titleLabel. A desktop with no
                // small font returns Qt's default font, which can exceed body text.
                font: Qt.font({
                    family: titleLabel.font.family,
                    weight: titleLabel.font.weight,
                    italic: titleLabel.font.italic,
                    pixelSize: Math.max(1, Math.min(Kirigami.Theme.smallFont.pixelSize, Kirigami.Theme.defaultFont.pixelSize))
                })
                color: Kirigami.Theme.disabledTextColor
                visible: root.description.length > 0
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
            }
        }

        // Right side: control widget (default children)
        Row {
            id: controlContainer

            Layout.alignment: Qt.AlignVCenter | Qt.AlignRight
            // A positioner does not resize its children, so the slot is never
            // narrower than they are. A narrower slot leaves the control in
            // place, and the control then reaches past the right edge of the
            // card, which cuts it off. The title and the description take the
            // rest of the row, down to their minimum width.
            Layout.minimumWidth: controlContainer.implicitWidth
            spacing: Kirigami.Units.smallSpacing
        }
    }
}
