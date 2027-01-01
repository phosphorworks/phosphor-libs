// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls as QQC2
import QtQuick.Layouts
import org.kde.kirigami as Kirigami
import org.phosphor.control
import "LoaderHelpers.js" as PhosphorLoaderHelpers

/**
 * A tabbed place on a page where optional built-in tabs and other modules'
 * extension tabs appear together in deterministic order.
 *
 * A page with extension-only tabs (such as a priority page fed by mode
 * modules) sets settingsApp, pageId and slot:
 *
 *     TabExtensionSlot {
 *         Layout.fillWidth: true
 *         settingsApp: page.settingsApp
 *         pageId: "placement:priority"
 *         slot: "tabs"
 *     }
 *
 * A page that combines built-in tabs with module-contributed tabs also passes
 * builtInTabs. Tabs sort by ascending `order`, with built-in tabs ahead of
 * extension tabs on ties, then by moduleId and tabId. Each extension tab
 * renders inside an ExtensionFrame, so domain injection, settingsApp
 * injection, `sectionShown` hiding, error cards and search anchors behave
 * identically to ExtensionSlot.
 *
 * The slot shows while at least one tab is shown (`shownCount > 0`) and takes
 * no space otherwise. When `hideTabBarWhenSingle` is true, a single shown tab
 * renders its body without the tab bar. When a search anchor inside an
 * inactive tab is revealed by SettingsFlickable, activateTabForItem() switches
 * to that tab first.
 */
ColumnLayout {
    id: root

    required property ApplicationController settingsApp
    /** The page's scoped id, `<module>:<page>`. */
    required property string pageId
    /** The named extension point id on `pageId`. Defaults to `"tabs"`. */
    property string slot: "tabs"
    /**
     * Optional built-in tabs merged with extension tabs. Each entry provides
     * `tabId` (or `id`), `title` (or `name`), optional `iconName` (or `icon`),
     * and `order` (default 0). Provide a body with `tabComponent` (or
     * `component`) or `qmlSource` (or `source`) and optional
     * `initialProperties` (or `properties`). Set `tabVisible` (or `visible`,
     * default true) and `tabEnabled` (or `enabled`, default true) to control
     * tab state.
     */
    property var builtInTabs: []
    /** Hide the tab bar when only one tab is currently shown. */
    property bool hideTabBarWhenSingle: false
    /** Show the "From <Module>" caption inside extension tab bodies. */
    property bool showFrameCaption: false
    /**
     * Currently active tab id. Always points at a shown tab while
     * `shownCount > 0`, and `""` when no tab is shown.
     */
    property string currentTabId: ""
    /** Total tabs in the model (built-in plus extension), shown or not. */
    readonly property int count: tabModel.count
    /** Extension tabs currently listed in the model. */
    readonly property int extensionCount: tabModel.extensionCount
    /** How many tabs are currently shown (visible built-in plus shown extension frames). */
    readonly property int shownCount: root._shownCount
    /** Row index of `currentTabId` in `model`, or -1 when no tab is shown. */
    readonly property int currentIndex: root._currentIndex
    /** True while the tab bar is shown. */
    readonly property bool tabBarVisible: root.shownCount > (root.hideTabBarWhenSingle ? 1 : 0)
    /** Underlying merged tab model for introspection. */
    readonly property TabExtensionModel model: tabModel

    property int _shownCount: 0
    property int _currentIndex: -1
    property var _shownByTabId: ({})
    property bool _complete: false
    property bool _syncing: false
    property bool _pendingFocusRestore: false

    /** Emitted when a user action or selectTab() activates a tab. */
    signal tabActivated(string tabId)

    /** Select @p tabId when it exists, is shown, and is enabled (or no enabled tab is shown). */
    function selectTab(tabId: string): bool {
        if (tabId.length === 0)
            return false;
        let targetPane = null;
        let hasEnabledShownTab = false;
        for (let i = 0; i < paneRepeater.count; ++i) {
            const pane = paneRepeater.itemAt(i);
            if (pane === null || !pane.tabShown)
                continue;
            if (pane.tabEnabled)
                hasEnabledShownTab = true;
            if (pane.tabId === tabId)
                targetPane = pane;
        }
        if (targetPane === null)
            return false;
        if (!targetPane.tabEnabled && hasEnabledShownTab)
            return false;
        const changed = root.currentTabId !== tabId;
        if (changed) {
            root.currentTabId = tabId;
            root.tabActivated(tabId);
        }
        return true;
    }

    /**
     * Switch to the shown tab that contains @p item, for SettingsFlickable's
     * deep-link reveal. Returns true when @p item belongs to a selectable shown tab.
     */
    function activateTabForItem(item: Item): bool {
        if (!item)
            return false;
        for (let p = item; p !== null && p !== root; p = p.parent) {
            if (p.parent !== root)
                continue;
            for (let i = 0; i < paneRepeater.count; ++i) {
                const pane = paneRepeater.itemAt(i);
                if (pane === p)
                    return pane.tabShown ? root.selectTab(pane.tabId) : false;
            }
        }
        return false;
    }

    function _syncTabs() {
        if (!root._complete || root._syncing)
            return;
        root._syncing = true;

        let focusedTabId = "";
        let focusedButtonDisabled = false;
        for (let i = 0; i < buttonRepeater.count; ++i) {
            const btn = buttonRepeater.itemAt(i);
            if (btn !== null && btn.activeFocus) {
                focusedTabId = btn.tabId;
                focusedButtonDisabled = !btn.enabled;
                break;
            }
        }

        const shownMap = {};
        const enabledMap = {};
        let shown = 0;
        let activeIndex = -1;
        let activeDisabledIndex = -1;
        let seenCurrentInRepeater = false;
        let firstShownIndex = -1;
        let firstShownId = "";
        let firstEnabledIndex = -1;
        let firstEnabledId = "";

        for (let i = 0; i < paneRepeater.count; ++i) {
            const pane = paneRepeater.itemAt(i);
            if (pane === null)
                continue;
            const rowIndex = pane.index;
            const isShown = pane.tabShown === true;
            shownMap[pane.tabId] = isShown;
            enabledMap[pane.tabId] = pane.tabEnabled === true;
            if (pane.tabId === root.currentTabId)
                seenCurrentInRepeater = true;
            if (!isShown)
                continue;
            ++shown;
            if (firstShownIndex < 0 || rowIndex < firstShownIndex) {
                firstShownIndex = rowIndex;
                firstShownId = pane.tabId;
            }
            if (pane.tabEnabled && (firstEnabledIndex < 0 || rowIndex < firstEnabledIndex)) {
                firstEnabledIndex = rowIndex;
                firstEnabledId = pane.tabId;
            }
            if (pane.tabId === root.currentTabId) {
                if (pane.tabEnabled)
                    activeIndex = rowIndex;
                else
                    activeDisabledIndex = rowIndex;
            }
        }

        const waitingForCurrentPane = root.currentTabId.length > 0 && (paneRepeater.count < tabModel.count || (tabModel.hasTab(root.currentTabId) && !seenCurrentInRepeater));

        root._shownByTabId = shownMap;
        root._shownCount = shown;

        if (activeIndex >= 0) {
            root._currentIndex = activeIndex;
        } else if (waitingForCurrentPane) {
            root._currentIndex = -1;
        } else if (firstEnabledIndex >= 0) {
            root._currentIndex = firstEnabledIndex;
            root.currentTabId = firstEnabledId;
        } else if (activeDisabledIndex >= 0) {
            root._currentIndex = activeDisabledIndex;
        } else if (firstShownIndex >= 0) {
            root._currentIndex = firstShownIndex;
            root.currentTabId = firstShownId;
        } else {
            root._currentIndex = -1;
            if (root.currentTabId.length > 0)
                root.currentTabId = "";
        }

        const focusLost = root._pendingFocusRestore || (focusedTabId.length > 0 && (shownMap[focusedTabId] !== true || enabledMap[focusedTabId] !== true || focusedButtonDisabled || !root.tabBarVisible));
        if (focusLost && !waitingForCurrentPane) {
            root._pendingFocusRestore = false;
            let restored = false;
            if (root.tabBarVisible && root.currentTabId.length > 0) {
                for (let i = 0; i < buttonRepeater.count; ++i) {
                    const fallbackButton = buttonRepeater.itemAt(i);
                    if (fallbackButton !== null && fallbackButton.tabId === root.currentTabId && fallbackButton.visible && fallbackButton.enabled) {
                        fallbackButton.forceActiveFocus(Qt.TabFocusReason);
                        restored = true;
                        break;
                    }
                }
            }
            if (!restored && root.currentTabId.length > 0) {
                for (let i = 0; i < paneRepeater.count; ++i) {
                    const activePane = paneRepeater.itemAt(i);
                    if (activePane !== null && activePane.tabId === root.currentTabId && activePane.visible) {
                        activePane.forceActiveFocus(Qt.TabFocusReason);
                        restored = true;
                        break;
                    }
                }
            }
            if (!restored && root.visible)
                root.forceActiveFocus(Qt.TabFocusReason);
            for (let i = 0; i < buttonRepeater.count; ++i) {
                const btn = buttonRepeater.itemAt(i);
                if (btn !== null && !btn.activeFocus)
                    btn._hadActiveFocus = false;
            }
        }

        root._syncing = false;
    }

    function _moveFocus(fromIndex: int, delta: int) {
        const total = buttonRepeater.count;
        if (total <= 0)
            return;
        const reason = delta < 0 ? Qt.BacktabFocusReason : Qt.TabFocusReason;
        for (let step = 1; step <= total; ++step) {
            const candidate = (fromIndex + delta * step + total * step) % total;
            const button = buttonRepeater.itemAt(candidate);
            if (button !== null && button.visible && button.enabled) {
                button.forceActiveFocus(reason);
                root.selectTab(button.tabId);
                return;
            }
        }
    }

    function _focusEdge(fromStart: bool) {
        const total = buttonRepeater.count;
        const reason = fromStart ? Qt.TabFocusReason : Qt.BacktabFocusReason;
        for (let step = 0; step < total; ++step) {
            const candidate = fromStart ? step : (total - 1 - step);
            const button = buttonRepeater.itemAt(candidate);
            if (button !== null && button.visible && button.enabled) {
                button.forceActiveFocus(reason);
                root.selectTab(button.tabId);
                return;
            }
        }
    }

    visible: root.shownCount > 0
    spacing: Kirigami.Units.largeSpacing
    onCurrentTabIdChanged: root._syncTabs()
    onTabBarVisibleChanged: {
        if (!root._complete || root._syncing || root.tabBarVisible)
            return;
        let hadButtonFocus = false;
        for (let i = 0; i < buttonRepeater.count; ++i) {
            const btn = buttonRepeater.itemAt(i);
            if (btn !== null && (btn.activeFocus || btn._hadActiveFocus)) {
                btn._hadActiveFocus = false;
                hadButtonFocus = true;
            }
        }
        if (hadButtonFocus) {
            root._pendingFocusRestore = true;
            root._syncTabs();
        }
    }
    Component.onCompleted: {
        root._complete = true;
        root._syncTabs();
    }

    TabExtensionModel {
        id: tabModel

        settingsApp: root.settingsApp
        pageId: root.pageId
        slot: root.slot
        builtInTabs: root.builtInTabs
    }

    QQC2.ButtonGroup {
        id: tabButtonGroup

        exclusive: true
    }

    ColumnLayout {
        id: tabBarContainer

        objectName: "tab-extension-bar"
        Layout.fillWidth: true
        visible: root.tabBarVisible
        spacing: 0

        RowLayout {
            id: tabStrip

            Layout.fillWidth: true
            spacing: Kirigami.Units.smallSpacing
            Accessible.role: Accessible.PageTabList
            Accessible.name: root.Accessible.name.length > 0 ? root.Accessible.name : qsTr("Tabs")

            Repeater {
                id: buttonRepeater

                model: tabModel
                onItemRemoved: (index, item) => {
                    if (item !== null && (item.activeFocus || item._hadActiveFocus)) {
                        root._pendingFocusRestore = true;
                        Qt.callLater(root._syncTabs);
                    }
                }

                delegate: QQC2.TabButton {
                    id: tabButton

                    required property int index
                    required property string tabId
                    required property string title
                    required property string iconName
                    required property bool tabEnabled

                    property bool _hadActiveFocus: false

                    objectName: "tab-extension-button:" + tabButton.tabId
                    visible: root._shownByTabId[tabButton.tabId] === true
                    enabled: tabButton.tabEnabled
                    text: tabButton.title
                    icon.name: tabButton.iconName
                    checkable: true
                    QQC2.ButtonGroup.group: tabButtonGroup
                    checked: root.currentTabId === tabButton.tabId
                    Accessible.role: Accessible.PageTab
                    Accessible.name: tabButton.title
                    Accessible.checked: tabButton.checked
                    Accessible.selectable: true
                    Accessible.selected: tabButton.checked

                    onActiveFocusChanged: {
                        if (tabButton.activeFocus) {
                            tabButton._hadActiveFocus = true;
                        } else if (tabButton.enabled && tabButton.visible && tabButton.parent !== null) {
                            tabButton._hadActiveFocus = false;
                        }
                    }
                    onVisibleChanged: {
                        if (tabButton.visible && !tabButton.activeFocus)
                            tabButton._hadActiveFocus = false;
                    }
                    onEnabledChanged: {
                        if (!tabButton.enabled && tabButton._hadActiveFocus) {
                            tabButton._hadActiveFocus = false;
                            root._pendingFocusRestore = true;
                            Qt.callLater(root._syncTabs);
                        } else if (tabButton.enabled && !tabButton.activeFocus) {
                            tabButton._hadActiveFocus = false;
                        }
                    }
                    onClicked: root.selectTab(tabButton.tabId)
                    Keys.onLeftPressed: root._moveFocus(tabButton.index, tabStrip.LayoutMirroring.enabled ? 1 : -1)
                    Keys.onRightPressed: root._moveFocus(tabButton.index, tabStrip.LayoutMirroring.enabled ? -1 : 1)
                    Keys.onPressed: event => {
                        if (event.key === Qt.Key_Home) {
                            root._focusEdge(true);
                            event.accepted = true;
                        } else if (event.key === Qt.Key_End) {
                            root._focusEdge(false);
                            event.accepted = true;
                        }
                    }
                }
            }

            Item {
                Layout.fillWidth: true
            }
        }

        Kirigami.Separator {
            Layout.fillWidth: true
        }
    }

    Repeater {
        id: paneRepeater

        model: tabModel
        onItemAdded: root._syncTabs()
        onItemRemoved: root._syncTabs()

        delegate: ColumnLayout {
            id: pane

            required property int index
            required property string tabId
            required property string title
            required property string iconName
            required property bool isExtension
            required property url qmlSource
            required property Component tabComponent
            required property var initialProperties
            required property bool tabVisible
            required property bool tabEnabled
            required property string extensionId
            required property string moduleName
            required property string modulePageId
            required property string modulePageAction
            required property QtObject domain
            required property bool failed
            required property bool moduleFailed
            required property bool disabledAfterCrash
            required property string error

            readonly property bool tabShown: pane.isExtension ? (pane.tabVisible && (extensionLoader.item === null || extensionLoader.item.shown)) : pane.tabVisible
            readonly property bool isActive: pane.tabShown && root.currentTabId === pane.tabId

            property bool _complete: false

            function _applyBuiltInProperties() {
                if (!builtInLoader.item)
                    return;
                PhosphorLoaderHelpers.injectIfAssignable(builtInLoader.item, "settingsApp", root.settingsApp);
                if (pane.tabComponent && pane.initialProperties) {
                    const keys = Object.keys(pane.initialProperties);
                    for (let i = 0; i < keys.length; ++i)
                        PhosphorLoaderHelpers.injectIfAssignable(builtInLoader.item, keys[i], pane.initialProperties[keys[i]]);
                }
            }

            function _loadBuiltIn() {
                if (pane.isExtension) {
                    builtInLoader.source = "";
                    builtInLoader.sourceComponent = null;
                    return;
                }
                if (pane.tabComponent) {
                    builtInLoader.source = "";
                    if (builtInLoader.sourceComponent === pane.tabComponent && builtInLoader.item)
                        pane._applyBuiltInProperties();
                    else
                        builtInLoader.sourceComponent = pane.tabComponent;
                } else if (pane.qmlSource.toString().length > 0) {
                    builtInLoader.sourceComponent = null;
                    builtInLoader.setSource(pane.qmlSource, pane.initialProperties ? pane.initialProperties : ({}));
                } else {
                    builtInLoader.source = "";
                    builtInLoader.sourceComponent = null;
                }
            }

            function _scheduleBuiltInLoad() {
                if (pane._complete)
                    builtInReloadTimer.restart();
            }

            objectName: "tab-extension-pane:" + pane.tabId
            Layout.fillWidth: true
            visible: pane.isActive
            spacing: 0
            Accessible.role: Accessible.Pane
            Accessible.name: pane.title

            onIndexChanged: root._syncTabs()
            onTabShownChanged: root._syncTabs()
            onTabEnabledChanged: root._syncTabs()
            onIsExtensionChanged: pane._scheduleBuiltInLoad()
            onQmlSourceChanged: pane._scheduleBuiltInLoad()
            onTabComponentChanged: pane._scheduleBuiltInLoad()
            onInitialPropertiesChanged: pane._scheduleBuiltInLoad()
            Component.onCompleted: {
                pane._complete = true;
                if (!pane.isExtension)
                    pane._loadBuiltIn();
                root._syncTabs();
            }

            Timer {
                id: builtInReloadTimer

                interval: 0
                onTriggered: pane._loadBuiltIn()
            }

            Loader {
                id: builtInLoader

                objectName: "tab-extension-builtin-loader"
                active: !pane.isExtension
                visible: !pane.isExtension && builtInLoader.status === Loader.Ready
                Layout.fillWidth: true
                Layout.preferredHeight: builtInLoader.item ? builtInLoader.item.implicitHeight : 0

                onLoaded: {
                    PhosphorLoaderHelpers.bindItemWidthToLoader(builtInLoader);
                    pane._applyBuiltInProperties();
                }
            }

            Connections {
                target: root

                function onSettingsAppChanged() {
                    if (!pane.isExtension && builtInLoader.item)
                        PhosphorLoaderHelpers.injectIfAssignable(builtInLoader.item, "settingsApp", root.settingsApp);
                }
            }

            Loader {
                id: extensionLoader

                objectName: "tab-extension-frame-loader"
                active: pane.isExtension
                visible: pane.isExtension
                Layout.fillWidth: true
                Layout.preferredHeight: extensionLoader.item ? extensionLoader.item.implicitHeight : 0

                sourceComponent: Component {
                    ExtensionFrame {
                        width: extensionLoader.width
                        extensionId: pane.extensionId
                        moduleName: pane.moduleName
                        modulePageId: pane.modulePageId
                        modulePageAction: pane.modulePageAction
                        qmlSource: pane.qmlSource
                        domain: pane.domain
                        failed: pane.failed
                        moduleFailed: pane.moduleFailed
                        disabledAfterCrash: pane.disabledAfterCrash
                        error: pane.error
                        settingsApp: root.settingsApp
                        showCaption: root.showFrameCaption
                    }
                }
            }
        }
    }

    Connections {
        target: tabModel

        function onRowsMoved() {
            root._syncTabs();
        }
    }
}
