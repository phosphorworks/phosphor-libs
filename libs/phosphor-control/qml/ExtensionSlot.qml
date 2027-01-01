// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import org.kde.kirigami as Kirigami
import org.phosphor.control

/**
 * A place on a page where other modules' sections appear.
 *
 * PageHost puts one at the top and one at the bottom of every page. A page
 * puts one before or after each anchor it lists in its metadata, or at a
 * named extension point:
 *
 *     ExtensionSlot {
 *         Layout.fillWidth: true
 *         settingsApp: page.settingsApp
 *         pageId: "placement:snapping"
 *         slot: "after:drag-modifier"
 *     }
 *
 * Each section the host resolved for that slot is shown in a
 * ExtensionFrame, in the order the extensions ask for. The slot shows while
 * one of its frames shows (see ExtensionFrame's `shown`), and takes no space
 * otherwise. settingsApp may arrive after the slot is built, as it does on a
 * page that does not pass context (PageHost assigns that page its
 * settingsApp once the page is created), and the sections appear then.
 */
ColumnLayout {
    id: root

    required property ApplicationController settingsApp
    /** The page's scoped id, `<module>:<page>`. */
    required property string pageId
    /** `top`, `bottom`, `before:<anchor>`, `after:<anchor>`, or an extension point id. */
    required property string slot
    /** How many sections the slot lists, shown or not. */
    readonly property int count: sections.count
    /** How many of its frames show (ExtensionFrame's `shown`). */
    readonly property int shownCount: root._shownCount

    property int _shownCount: 0

    // Counted again when a frame comes, goes or changes `shown`. A frame that
    // goes is out of the Repeater already when itemRemoved arrives.
    function _countShown() {
        let n = 0;
        for (let i = 0; i < frames.count; ++i) {
            const frame = frames.itemAt(i) as ExtensionFrame;
            if (frame !== null && frame.shown)
                ++n;
        }
        root._shownCount = n;
    }

    visible: root.shownCount > 0
    spacing: Kirigami.Units.largeSpacing

    Repeater {
        id: frames

        onItemAdded: root._countShown()
        onItemRemoved: root._countShown()
        model: ExtensionSlotModel {
            id: sections

            settingsApp: root.settingsApp
            pageId: root.pageId
            slot: root.slot
        }

        delegate: ExtensionFrame {
            required modulePageAction

            Layout.fillWidth: true
            settingsApp: root.settingsApp
            onShownChanged: root._countShown()
        }
    }
}
