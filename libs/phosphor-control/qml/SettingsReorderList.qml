// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import org.kde.kirigami as Kirigami
import org.phosphor.animation
import "SearchAnchorHelpers.js" as SearchAnchors

/**
 * @brief Generic drag-reorderable, variable-height column of arbitrary rows.
 *
 * It owns the mechanics of a list that the user sorts:
 *   - the left-edge drag-handle strip (grip icon + drag MouseArea),
 *   - Alt+Up / Alt+Down keyboard reorder,
 *   - the per-row height publishing + prefix-sum offset cache that keeps the
 *     drop preview correct when rows differ in height (e.g. one is expanded).
 *
 * It is item-agnostic: the consumer supplies `items` (an array), tells the
 * container how to read a stable id and the reorderable flag off an item
 * (`idOf` / `reorderableOf`), provides the per-row content as `rowDelegate`,
 * and commits a move by handling `moveRequested(fromIndex, toIndex)`. The row
 * content reads its data from the Loader that hosts it: `parent.rowModelData`,
 * `parent.rowIndex`, `parent.rowReorderable`.
 *
 * Keyboard: each row's host item is the tab stop. Alt+Up / Alt+Down move it,
 * and Space, Enter or Return call the row content's `toggle()` when it has one
 * (a row with the property `keyboardHosted` is told through it that the host
 * owns its focus). A row content may publish `accessibleRowName`, which
 * then names the row for assistive technology instead of `accessibleNameOf`:
 * a row that edits its own name in place can keep that current, which a
 * resolver reading the unchanged `items` entry cannot.
 *
 * Usage:
 *   SettingsReorderList {
 *       items: root.fonts
 *       idOf: item => item
 *       onMoveRequested: (from, to) => root.move(from, to)
 *       rowDelegate: Component { Label { text: parent.rowModelData } }
 *   }
 */
Item {
    id: root

    /// The row entries, in display order. Snapshotted here so the Repeater
    /// delegate's `modelData` doesn't collide with the array reference.
    required property var items
    /// Whether drag / keyboard reordering is offered at all. Per-item pinning
    /// still applies via `reorderableOf`.
    property bool reorderingEnabled: true
    /// Stable string id for an item. It keys the height cache and the deep-link
    /// anchor so reorders don't invalidate them. Default reads `item.id`.
    property var idOf: function (item) {
        return (item && item.id !== undefined) ? item.id : "";
    }
    /// Whether a given item may be reordered (managed/pinned rows return false).
    property var reorderableOf: function (item) {
        return true;
    }
    /// Optional human-readable name resolver for assistive technology: given
    /// an item, returns the name announced for its focusable row. Falls back
    /// to `idOf` when unset. Set it whenever the model carries a display
    /// name, so screen readers announce that instead of an opaque id.
    property var accessibleNameOf: null
    /// Optional deep-link anchor prefix ("rule:", …). Empty disables per-row
    /// anchor registration, for a list that search does not find.
    property string anchorPrefix: ""
    /// Per-row content. Its root reads `parent.rowModelData` / `parent.rowIndex`
    /// / `parent.rowReorderable` from the hosting Loader.
    default property Component rowDelegate

    /// Emitted on a committed drag drop or Alt+Up/Down. The consumer performs
    /// the actual reorder of its model (moveRule, chain-rewrite, …).
    signal moveRequested(int fromIndex, int toIndex)

    // Height of the header band the drag-handle column pins to (kept in the
    // header row rather than stretching through an expanded body), and the
    // fallback height for a freshly-instantiated delegate before its content has
    // reported its implicitHeight back. Set it at or below the consumer's
    // collapsed-row height so the grip never forces a gap under a short row.
    property real headerRowHeight: Kirigami.Units.gridUnit * 4

    // Drag state consumed by the per-delegate `visualOffset` cascade.
    property int dragFromIndex: -1
    property int dropTargetIndex: -1
    property bool isDragging: false

    // Per-id published height. Keyed by id (not index) so reorders don't
    // invalidate the map; reassigned whole on each publish so bindings re-run.
    property var delegateHeights: ({})

    // The id of the row a keyboard reorder just moved. A consumer commits a
    // move by REPLACING its `items` array, which the Repeater treats as a full
    // model reset: every delegate is destroyed and rebuilt, and the one that
    // had focus dies with it, so a second Alt+Up would go nowhere. Each rebuilt
    // delegate checks this against its own id and takes focus back when it
    // matches, which lands focus on the moved row at its NEW index. Cleared by
    // the delegate that claims it, so an ordinary rebuild (a reload, a filter
    // change) never steals focus from elsewhere in the page.
    property string pendingFocusId: ""

    // Per-id expansion state, for consumers whose row content expands. Keyed by
    // id and held HERE rather than on the row for the same reason the height
    // cache is: an `items` reassignment is a full model reset, so per-delegate
    // expansion state would be lost on every unrelated model change (another
    // row toggled, renamed, reordered). A row seeds itself from this map on
    // creation and writes back on toggle, so an expanded row stays expanded.
    // Because the recreated body re-reads its source data, it also comes
    // back showing the post-edit content rather than a stale snapshot.
    property var expandedIds: ({})

    // Prune cache entries whose id no longer appears in `items`, so the maps
    // don't grow across deletions (every publish copies the whole map).
    // Rebuilding here rather than deleting in Component.onDestruction is
    // deliberate: the Repeater treats an `items` reassignment as a full model
    // reset (destroy all, recreate all), so a destruction-time delete would
    // also drop the state of rows that are merely being recreated, collapsing
    // expanded rows to the fallback height until they republish.
    onItemsChanged: {
        var next = {};
        var nextExpanded = {};
        var kept = 0;
        var keptExpanded = 0;
        for (var i = 0; i < items.length; ++i) {
            var item = items[i];
            if (item === undefined || item === null)
                continue;
            var itemId = root.idOf(item);
            var h = delegateHeights[itemId];
            if (h !== undefined) {
                next[itemId] = h;
                kept++;
            }
            if (expandedIds[itemId] === true) {
                nextExpanded[itemId] = true;
                keptExpanded++;
            }
        }
        if (kept !== Object.keys(delegateHeights).length)
            delegateHeights = next;
        if (keptExpanded !== Object.keys(expandedIds).length)
            expandedIds = nextExpanded;
        // A pending focus restore whose row is gone from the model (removed
        // rather than moved) can never be claimed, so drop it here instead of
        // letting it sit and grab focus off a later unrelated rebuild.
        if (pendingFocusId.length > 0 && next[pendingFocusId] === undefined && !_containsId(pendingFocusId))
            pendingFocusId = "";
    }

    function _containsId(itemId) {
        for (var i = 0; i < items.length; ++i) {
            var item = items[i];
            if (item !== undefined && item !== null && root.idOf(item) === itemId)
                return true;
        }
        return false;
    }

    function isRowExpanded(itemId) {
        return !!itemId && expandedIds[itemId] === true;
    }

    function setRowExpanded(itemId, on) {
        if (!itemId || root.isRowExpanded(itemId) === on)
            return;
        var copy = Object.assign({}, expandedIds);
        if (on)
            copy[itemId] = true;
        else
            delete copy[itemId];
        expandedIds = copy;
    }

    function setDelegateHeight(itemId, h) {
        if (!itemId || h <= 0 || delegateHeights[itemId] === h)
            return;
        var copy = Object.assign({}, delegateHeights);
        copy[itemId] = h;
        delegateHeights = copy;
    }

    function heightOf(idx) {
        if (idx < 0 || idx >= items.length)
            return headerRowHeight;
        var item = items[idx];
        if (item === undefined || item === null)
            return headerRowHeight;
        var h = delegateHeights[root.idOf(item)];
        return (h !== undefined && h > 0) ? h : headerRowHeight;
    }

    // Prefix-sum of row heights: `_offsets[i]` is the cumulative Y of row i.
    readonly property var _offsets: {
        var arr = [0];
        for (var i = 0; i < items.length; ++i)
            arr.push(arr[i] + heightOf(i));
        return arr;
    }

    // Bring a row into view inside the nearest scrolling ancestor. A keyboard
    // reorder moves the focused row, and the next chord would otherwise act
    // on a row the user can no longer see.
    function _ensureVisible(item) {
        var flick = root.parent;
        while (flick && !(flick.contentItem !== undefined && typeof flick.contentY === "number" && typeof flick.contentHeight === "number"))
            flick = flick.parent;
        if (!flick || !item)
            return;
        var top = item.mapToItem(flick.contentItem, 0, 0).y;
        var bottom = top + item.height;
        var next = flick.contentY;
        if (top < next)
            next = top;
        else if (bottom > next + flick.height)
            next = bottom - flick.height;
        flick.contentY = Math.max(0, Math.min(next, Math.max(0, flick.contentHeight - flick.height)));
    }

    // Reset the drag state a pressed grip set up, without committing a move.
    function _endDrag() {
        root.isDragging = false;
        root.dragFromIndex = -1;
        root.dropTargetIndex = -1;
    }

    function cumulativeY(idx) {
        return root._offsets[Math.max(0, Math.min(idx, items.length))] || 0;
    }

    function slotIndexAt(centerY) {
        for (var i = 0; i < items.length; ++i) {
            if (centerY < root._offsets[i + 1])
                return i;
        }
        return Math.max(0, items.length - 1);
    }

    readonly property real totalHeight: root._offsets[items.length] || 0
    readonly property real draggedHeight: dragFromIndex >= 0 ? heightOf(dragFromIndex) : headerRowHeight

    Layout.fillWidth: true
    Layout.preferredHeight: totalHeight
    implicitHeight: totalHeight
    clip: true

    // The rows announce themselves as ListItems, so the container announcing
    // itself as a List is what lets assistive technology report "item 2 of 5"
    // instead of five unrelated items.
    Accessible.role: Accessible.List

    Repeater {
        model: root.items

        delegate: Item {
            id: delegateRoot

            required property var modelData
            required property int index

            readonly property string _itemId: root.idOf(modelData)
            readonly property bool reorderable: root.reorderingEnabled && root.reorderableOf(modelData)

            readonly property real baseY: root.cumulativeY(index)
            readonly property real visualOffset: {
                if (!root.isDragging || index === root.dragFromIndex)
                    return 0;

                var from = root.dragFromIndex;
                var to = root.dropTargetIndex;
                if (from < 0 || to < 0)
                    return 0;

                if (from < to) {
                    if (index > from && index <= to)
                        return -root.draggedHeight;
                } else if (index >= to && index < from) {
                    return root.draggedHeight;
                }
                return 0;
            }

            readonly property real actualHeight: rowLayout.implicitHeight
            onActualHeightChanged: root.setDelegateHeight(delegateRoot._itemId, actualHeight)

            // The key this row registered under, captured at registration
            // time. `_itemId` is a live binding on `modelData`, and during a
            // model reset modelData detaches before Component.onDestruction
            // runs. It would re-evaluate to "" through idOf's null-safe
            // default and unregister the bare prefix instead of the real key.
            // unregisterSearchAnchor matches on item identity, so that wrong
            // key is a silent no-op and the real entry leaks, leaving the
            // page's anchor map pointing at a destroyed Item. Caching the id
            // makes the two halves symmetric by construction.
            property string _anchorId: ""
            // True from this row's grip press until its release or cancel.
            // An external `items` change rebuilds every delegate, and one
            // destroyed mid-drag never sees its release, so its destruction
            // handler ends the drag instead.
            property bool _dragging: false

            Component.onCompleted: {
                root.setDelegateHeight(delegateRoot._itemId, actualHeight);
                // Take back the focus a keyboard reorder lost when the commit
                // reset the model (see root.pendingFocusId). Cleared first, so
                // no later rebuild claims it a second time.
                if (root.pendingFocusId.length > 0 && root.pendingFocusId === delegateRoot._itemId) {
                    root.pendingFocusId = "";
                    delegateRoot.forceActiveFocus(Qt.OtherFocusReason);
                    Qt.callLater(function () {
                        if (typeof delegateRoot === "undefined" || !delegateRoot)
                            return;
                        root._ensureVisible(delegateRoot);
                    });
                }
                if (root.anchorPrefix.length > 0) {
                    Qt.callLater(function () {
                        // The coalesced callback can fire after this row has
                        // been destroyed (model churn during fast filtering
                        // or reloads); the dying context resolves ids to
                        // undefined. Bail before dereferencing rather than
                        // throwing (same guard as the sibling delegates).
                        if (typeof delegateRoot === "undefined" || !delegateRoot || !delegateRoot.modelData)
                            return;
                        var pg = SearchAnchors.pageFor(delegateRoot);
                        if (pg) {
                            delegateRoot._anchorId = root.anchorPrefix + delegateRoot._itemId;
                            pg.registerSearchAnchor(delegateRoot._anchorId, delegateRoot);
                        }
                    });
                }
            }
            Component.onDestruction: {
                if (delegateRoot._dragging)
                    root._endDrag();
                // Empty means registration never happened (no anchor prefix,
                // no hosting page, or the row died before the callLater ran),
                // so there is nothing to shed.
                if (delegateRoot._anchorId.length === 0)
                    return;
                var pg = SearchAnchors.pageFor(delegateRoot);
                if (pg)
                    pg.unregisterSearchAnchor(delegateRoot._anchorId, delegateRoot);
            }

            width: root.width
            height: actualHeight
            y: baseY + visualOffset
            z: dragArea.drag.active ? 100 : 0
            activeFocusOnTab: true

            // Focus ring. The row is keyboard-reachable and Alt+Up/Down acts
            // on whichever row holds focus, so without a visual there is no
            // way to tell which row the next chord will move. Same recipe as
            // SettingsCard's focusable header.
            // Declared BEFORE the row content but stacked above it: every
            // consumer's row is an ItemDelegate whose styled background fills
            // the row on hover and press, which is exactly when the user is
            // interacting, so a ring painting underneath would be dimmed or
            // hidden at the only moment it matters.
            Rectangle {
                anchors.fill: parent
                z: 1
                visible: delegateRoot.activeFocus
                color: "transparent"
                radius: Kirigami.Units.smallSpacing
                border.width: 1
                border.color: Kirigami.Theme.focusColor
            }

            // Whether the loaded row content expands (its
            // `expandable` plus its `toggle()`), read once per access because
            // the Loader's item can change.
            readonly property bool _rowExpandable: !!rowLoader.item && rowLoader.item.expandable === true && typeof rowLoader.item.toggle === "function"

            Accessible.role: Accessible.ListItem
            Accessible.name: {
                var published = rowLoader.item ? rowLoader.item.accessibleRowName : undefined;
                if (typeof published === "string" && published.length > 0)
                    return published;
                return root.accessibleNameOf ? root.accessibleNameOf(modelData) : (root.idOf(modelData) || "");
            }
            // The row is keyboard-reachable and the keys that act on it are
            // not discoverable any other way, so they are announced with the
            // row. A row that cannot be moved says so instead, rather than
            // offering a chord that does nothing. "Row", not "Position": a
            // row may carry a field of its own called Position.
            Accessible.description: {
                var parts = [];
                if (root.reorderingEnabled) {
                    if (!delegateRoot.reorderable)
                        parts.push(qsTr("This row cannot be reordered."));
                    else
                        parts.push(qsTr("Row %1 of %2. Press Alt+Up or Alt+Down to move this row.").arg(delegateRoot.index + 1).arg(root.items.length));
                }
                if (delegateRoot._rowExpandable)
                    parts.push(qsTr("Press Enter or Space to show or hide its details."));
                return parts.join(" ");
            }

            Keys.onPressed: event => {
                // Only for keys pressed on the row itself. A key a control
                // inside the row leaves unaccepted propagates up to here, and
                // Alt+Up in the row's own text field or spin box must not
                // move the row out from under the user mid-edit.
                if (!delegateRoot.activeFocus)
                    return;
                if ((event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier && (event.key === Qt.Key_Space || event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
                    if (delegateRoot._rowExpandable) {
                        event.accepted = true;
                        rowLoader.item.toggle();
                    }
                    return;
                }
                if (!(event.modifiers & Qt.AltModifier))
                    return;
                if (!delegateRoot.reorderable)
                    return;
                // Held in locals: a committed move resets the model, which
                // destroys this delegate inside moveRequested(), and its ids
                // (root, delegateRoot) stop resolving after that.
                var column = root;
                var movedId = delegateRoot._itemId;
                var snapshot = root.items;
                var from = delegateRoot.index;
                var to = from;
                if (event.key === Qt.Key_Up) {
                    event.accepted = true;
                    if (from <= 0)
                        return;
                    to = from - 1;
                } else if (event.key === Qt.Key_Down) {
                    event.accepted = true;
                    if (from >= snapshot.length - 1)
                        return;
                    to = from + 1;
                } else {
                    return;
                }
                // Claimed by whichever rebuilt delegate carries this id, so
                // the moved row keeps focus and the next Alt+Up/Down goes to
                // the same row rather than nowhere.
                column.pendingFocusId = movedId;
                column.moveRequested(from, to);
                // A consumer may DECLINE the move, for instance when the
                // source index falls outside its own model by the time the
                // move arrives. No rebuild follows a decline, so no
                // delegate can ever claim the arm, and the prune above only
                // drops an id that has left `items`. This one is still there.
                // The arm would sit until some later, unrelated rebuild
                // claimed it and yanked focus to that row. A commit always
                // REPLACES `items` (that is what resets the Repeater and makes
                // the whole restore necessary), so an unchanged array means
                // the move did not happen: disarm. Guarded on the id as well,
                // because a synchronous rebuild may already have claimed and
                // cleared it, and re-clearing then would be harmless but the
                // guard keeps the two halves honest. Only the locals are read
                // here: on a committed move this delegate is already
                // destroyed.
                if (column.items === snapshot && column.pendingFocusId === movedId)
                    column.pendingFocusId = "";
            }

            // The expandable and expanded states of the loaded row for the
            // accessibility tree, where this Qt has them (see
            // AccessibleExpansion: a file that assigns them directly does not
            // load on Qt 6.11).
            AccessibleExpansion {
                target: delegateRoot
                expandable: delegateRoot._rowExpandable
                expanded: delegateRoot._rowExpandable && rowLoader.item.expanded === true
            }

            RowLayout {
                id: rowLayout

                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                spacing: 0

                // Drag-handle column. A scoped MouseArea, so clicks on the row's
                // own buttons still reach them.
                Item {
                    Layout.alignment: Qt.AlignTop
                    Layout.preferredWidth: Kirigami.Units.iconSizes.smallMedium + Kirigami.Units.largeSpacing
                    Layout.preferredHeight: root.headerRowHeight

                    Kirigami.Icon {
                        anchors.centerIn: parent
                        width: Kirigami.Units.iconSizes.smallMedium
                        height: Kirigami.Units.iconSizes.smallMedium
                        source: "handle-sort"
                        visible: delegateRoot.reorderable
                        opacity: dragArea.containsMouse || dragArea.drag.active ? 0.7 : 0.3

                        // The grip is the only affordance for reordering and
                        // nothing else names the keyboard alternative.
                        ToolTip.visible: dragArea.containsMouse && !dragArea.drag.active
                        ToolTip.delay: Kirigami.Units.toolTipDelay
                        ToolTip.text: qsTr("Drag to reorder, or press Alt+Up or Alt+Down.")
                    }

                    // Pinned indicator for non-reorderable rows.
                    Kirigami.Icon {
                        anchors.centerIn: parent
                        width: Kirigami.Units.iconSizes.small
                        height: Kirigami.Units.iconSizes.small
                        source: "lock"
                        visible: !delegateRoot.reorderable && root.reorderingEnabled
                        opacity: 0.3
                    }

                    MouseArea {
                        id: dragArea

                        enabled: delegateRoot.reorderable
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                        drag.target: delegateRoot
                        drag.axis: Drag.YAxis
                        drag.minimumY: 0
                        drag.maximumY: Math.max(0, root.totalHeight - delegateRoot.actualHeight)

                        onPressed: {
                            // Take focus onto the row first, so an edit still
                            // open in one of its fields (a half-typed rename)
                            // commits on its focus loss before the reorder
                            // rewrites the model, instead of being lost to it.
                            delegateRoot.forceActiveFocus(Qt.MouseFocusReason);
                            // A commit the store did not take as written makes
                            // the consumer rebuild its rows from the store,
                            // which destroys this one; there is then nothing
                            // left to drag.
                            if (typeof delegateRoot === "undefined" || !delegateRoot || !delegateRoot.modelData)
                                return;
                            delegateRoot._dragging = true;
                            root.dragFromIndex = delegateRoot.index;
                            root.dropTargetIndex = delegateRoot.index;
                            root.isDragging = true;
                        }
                        // A grab taken away mid-drag (a popup, a window
                        // switch) ends the drag without a drop.
                        onCanceled: {
                            delegateRoot._dragging = false;
                            root._endDrag();
                            delegateRoot.y = Qt.binding(function () {
                                return delegateRoot.baseY + delegateRoot.visualOffset;
                            });
                        }
                        onReleased: {
                            var from = root.dragFromIndex;
                            var to = root.dropTargetIndex;
                            delegateRoot._dragging = false;
                            root._endDrag();
                            // Snap the delegate back to its layout position
                            // before the consumer mutation reorders the model.
                            delegateRoot.y = Qt.binding(function () {
                                return delegateRoot.baseY + delegateRoot.visualOffset;
                            });
                            // BOTH indices are range-checked against the model
                            // as it stands now. The model can shrink mid-drag
                            // (an async consumer refresh), which leaves the
                            // index captured on press pointing past the end,
                            // and the consumer would then act on an
                            // out-of-range source.
                            if (from >= 0 && to >= 0 && from !== to && from < root.items.length && to < root.items.length)
                                root.moveRequested(from, to);
                        }
                        onPositionChanged: {
                            if (drag.active) {
                                var centerY = delegateRoot.y + delegateRoot.actualHeight / 2;
                                var targetIndex = root.slotIndexAt(centerY);
                                if (targetIndex !== root.dropTargetIndex)
                                    root.dropTargetIndex = targetIndex;
                            }
                        }
                    }
                }

                // Consumer-supplied row content. Reads its data off this Loader.
                Loader {
                    id: rowLoader

                    Layout.fillWidth: true
                    // Top-aligned, never centered: a row SHORTER than the grip
                    // column would otherwise render vertically centered while
                    // collapsed and snap to the top the moment its expansion
                    // makes it the tallest child (an upward jump on expand).
                    // Rows taller than the grip (every pre-existing consumer)
                    // are unaffected: the tallest child sits at the top either
                    // way.
                    Layout.alignment: Qt.AlignTop

                    property var rowModelData: delegateRoot.modelData
                    property int rowIndex: delegateRoot.index
                    property bool rowReorderable: delegateRoot.reorderable
                    // Expansion state for row content that expands. Deliberately
                    // NOT bound into the row's `expanded`: the shell toggles that
                    // by assignment, which would sever an incoming binding. The
                    // row seeds from `rowExpanded` once on creation and reports
                    // every later toggle back through `setRowExpanded`.
                    readonly property bool rowExpanded: root.isRowExpanded(delegateRoot._itemId)

                    function setRowExpanded(on) {
                        root.setRowExpanded(delegateRoot._itemId, on);
                    }

                    sourceComponent: root.rowDelegate
                    // The host row is the tab stop (see the class comment).
                    onLoaded: {
                        if (item && item.keyboardHosted !== undefined)
                            item.keyboardHosted = true;
                    }
                }
            }

            Behavior on y {
                enabled: !dragArea.drag.active

                PhosphorMotionAnimation {
                    profile: "widget.reorder"
                    durationOverride: Kirigami.Units.longDuration
                }
            }
        }
    }
}
