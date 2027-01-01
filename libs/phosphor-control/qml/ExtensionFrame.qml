// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

import QtQuick
import QtQuick.Layouts
import QtQuick.Controls as QQC2
import QtQuick.Templates as T
import org.kde.kirigami as Kirigami
import org.phosphor.control
import "LoaderHelpers.js" as PhosphorLoaderHelpers
import "SearchAnchorHelpers.js" as SearchAnchors

/**
 * One section another module adds to a page, as ExtensionSlot lists it. The
 * required properties are ExtensionSlotModel's roles.
 *
 * Shows a caption naming the module the section comes from, then the
 * section's QML. The section is created with `domain` (the extension's
 * staging domain) already set, so it must declare a `domain` property
 * (QtObject, and it may be required) and can read it in
 * Component.onCompleted. It gets `settingsApp` assigned once it is created,
 * if it declares that, and the frame's settingsApp does not change after
 * that while the section stays (ExtensionSlot builds its frames only once it has
 * one, and PageHost and every page hand it the same one). When the
 * module did not load, or the section cannot be shown, a card says so in the
 * section's place, so the rest of the page still works. The host's own reason
 * goes below the card, except for a module turned off after a crash, where
 * the card says it all.
 *
 * A section that has nothing to show in some states declares
 * `property bool sectionShown`. Give it a binding. A `bool` property with
 * no value reads false, and then the frame stays hidden. While it is false,
 * the whole frame hides, caption included, and `shown` is false. It shows
 * again when the property turns true. A section that does not declare it always shows. A card for a
 * failure shows whatever the section declares. The frame reads the property
 * itself, not the section's `visible`, which reads false while the frame is
 * hidden.
 *
 * The frame is the search anchor ModuleHost's results name for the section,
 * `<module>:<extension>` (its extensionId). It registers under that anchor
 * with the nearest ancestor that has registerSearchAnchor(anchorId, item),
 * the call a page's reveal registry takes (PageHost hands that page the
 * pending anchor through its revealAnchor()), and unregisters with
 * unregisterSearchAnchor(anchorId, item) as it goes. A frame with no such
 * ancestor registers nowhere: PageHost's top and bottom slots sit outside the
 * page's scrolling area and are always on screen. A hidden frame keeps its
 * anchor. The page's reveal treats it as any hidden target and goes to the
 * nearest card, or to the top of the page.
 */
ColumnLayout {
    id: root

    required property string extensionId
    required property string moduleName
    /** The page that says why the module did not load: one of its own, or the page of the host that lists the modules. */
    required property string modulePageId
    /** The text of the button to that page. Empty for a page of the module, which has a text of its own. */
    property string modulePageAction: ""
    required property url qmlSource
    required property QtObject domain
    /** The section cannot be shown: see moduleFailed and error. */
    required property bool failed
    /** It cannot be shown because its module did not load. */
    required property bool moduleFailed
    required property bool disabledAfterCrash
    /** The host's untranslated reason when failed. */
    required property string error
    required property ApplicationController settingsApp
    /** Show the "From <Module>" caption above the section content. */
    property bool showCaption: true

    /**
     * The frame shows: a card for a failure, or a section that does not set
     * `sectionShown` to false.
     */
    // Duck-typed, as registerSearchAnchor is: a section that does not
    // declare the property reads undefined, so it shows.
    readonly property bool shown: root.failed || root._qmlFailed || root._domainGone || sectionLoader.item === null || sectionLoader.item.sectionShown !== false

    readonly property bool _qmlFailed: !root.failed && sectionLoader.status === Loader.Error
    // Listed as showable but its domain is gone: the provider has not
    // re-listed it yet, or never will. Nothing is built without a domain.
    readonly property bool _domainGone: !root.failed && root.domain === null
    // The required properties arrive one at a time, at creation and when the
    // row changes, so a load waits for all of them: once the frame is
    // complete, then once per change, after the rest of it has landed.
    property bool _complete: false
    // The registry the anchor went to, kept so the frame unregisters from the
    // same one even when it has been taken out of the tree by then. A typed
    // property, so it reads null once that registry is gone.
    property Item _anchorRegistry: null
    property string _registeredAnchor: ""

    function _registerSearchAnchor() {
        if (root._anchorRegistry !== null || root.extensionId.length === 0)
            return;
        for (let p = root.parent; p; p = p.parent) {
            if (typeof p.registerSearchAnchor === "function") {
                p.registerSearchAnchor(root.extensionId, root);
                root._anchorRegistry = p;
                root._registeredAnchor = root.extensionId;
                return;
            }
        }
    }

    function _unregisterSearchAnchor() {
        SearchAnchors.unregisterAnchor(root._anchorRegistry, root._registeredAnchor, root);
        root._anchorRegistry = null;
        root._registeredAnchor = "";
    }

    function _load() {
        if (root.failed || root.domain === null) {
            sectionLoader.source = "";
            return;
        }
        sectionLoader.setSource(root.qmlSource, {
            "domain": root.domain
        });
    }

    function _scheduleLoad() {
        if (root._complete)
            reloadTimer.restart();
    }

    objectName: "module-extension:" + root.extensionId
    visible: root.shown
    spacing: Kirigami.Units.smallSpacing
    Component.onCompleted: {
        root._complete = true;
        root._load();
        // Later, once the frame is in its slot and the slot on its page.
        Qt.callLater(root._registerSearchAnchor);
    }
    Component.onDestruction: root._unregisterSearchAnchor()
    onFailedChanged: root._scheduleLoad()
    onQmlSourceChanged: root._scheduleLoad()
    onDomainChanged: root._scheduleLoad()

    Timer {
        id: reloadTimer

        interval: 0
        onTriggered: root._load()
    }

    // Unshown styled label that carries the active style's and app's font
    // family, weight and slant without taking space in the layout.
    QQC2.Label {
        id: styleFontProbe

        visible: false
        Accessible.ignored: true
    }

    T.Label {
        objectName: "module-extension-caption"
        Layout.fillWidth: true
        visible: root.showCaption
        text: qsTr("From %1").arg(root.moduleName)
        textFormat: Text.PlainText
        // Use an unstyled T.Label with a fresh Qt.font() so the size never
        // collides with a style's pixelSize or pointSize binding. Family,
        // weight and slant follow styleFontProbe. A desktop with no small font
        // returns Qt's default font, which can exceed body text.
        font: Qt.font({
            family: styleFontProbe.font.family,
            weight: styleFontProbe.font.weight,
            italic: styleFontProbe.font.italic,
            pixelSize: Math.max(1, Math.min(Kirigami.Theme.smallFont.pixelSize, Kirigami.Theme.defaultFont.pixelSize))
        })
        color: Kirigami.Theme.disabledTextColor
        elide: Text.ElideRight
    }

    Loader {
        id: sectionLoader

        objectName: "module-extension-section"
        Layout.fillWidth: true
        visible: !root.failed && !root._domainGone && sectionLoader.status === Loader.Ready
        onLoaded: {
            PhosphorLoaderHelpers.bindItemWidthToLoader(sectionLoader);
            PhosphorLoaderHelpers.injectIfAssignable(sectionLoader.item, "settingsApp", root.settingsApp);
        }
    }

    Kirigami.InlineMessage {
        id: errorCard

        objectName: "module-extension-error"
        Layout.fillWidth: true
        visible: root.failed || root._qmlFailed || root._domainGone
        type: root.disabledAfterCrash ? Kirigami.MessageType.Warning : Kirigami.MessageType.Error
        text: {
            if (root.disabledAfterCrash)
                return qsTr("This section is turned off, because %1 closed unexpectedly the last time it loaded the module it comes from.").arg(Qt.application.displayName);
            if (root.moduleFailed)
                return qsTr("This section could not be shown, because the module it comes from did not load.");
            if (root._qmlFailed)
                return qsTr("This section could not be shown, because its QML did not load.");
            return qsTr("This section could not be shown.");
        }
        actions: [
            Kirigami.Action {
                objectName: "module-extension-open-module"
                visible: root.moduleFailed && root.modulePageId.length > 0
                icon.name: "go-next"
                text: root.modulePageAction.length > 0 ? root.modulePageAction : qsTr("Open Module Page")
                onTriggered: root.settingsApp.currentPageId = root.modulePageId
            }
        ]
    }

    // The host's own account of the failure, for a bug report, so it can be
    // selected and copied. Not translated: it names files, ids and contract
    // rules. Left out for a module turned off after a crash, as on
    // ModulePage: the card above already says that, translated.
    Kirigami.SelectableLabel {
        objectName: "module-extension-reason"
        Layout.fillWidth: true
        visible: root.failed && !root.disabledAfterCrash && root.error.length > 0
        text: root.error
        textFormat: TextEdit.PlainText
        wrapMode: TextEdit.Wrap
        color: Kirigami.Theme.disabledTextColor
    }
}
