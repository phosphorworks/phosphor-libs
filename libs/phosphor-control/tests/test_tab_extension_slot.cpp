// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "simple_page.h"

#include <PhosphorControl/ApplicationController.h>
#include <PhosphorControl/TabExtensionModel.h>

#include <QAccessible>
#include <QCoreApplication>
#include <QFile>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <memory>

using namespace PhosphorControl;
using PhosphorControlTest::SimplePage;

namespace {

QList<QQuickItem*> descendants(QQuickItem* item)
{
    QList<QQuickItem*> all;
    if (!item) {
        return all;
    }
    const QList<QQuickItem*> children = item->childItems();
    for (QQuickItem* child : children) {
        all.append(child);
        all.append(descendants(child));
    }
    return all;
}

QQuickItem* findItem(QQuickItem* root, const QString& objectName)
{
    const QList<QQuickItem*> all = descendants(root);
    for (QQuickItem* item : all) {
        if (item->objectName() == objectName) {
            return item;
        }
    }
    return nullptr;
}

QQuickItem* loadedExtensionSection(QQuickItem* pane)
{
    QQuickItem* const loader = findItem(pane, QStringLiteral("module-extension-section"));
    return loader ? loader->property("item").value<QQuickItem*>() : nullptr;
}

QQuickItem* loadedBuiltInItem(QQuickItem* pane)
{
    QQuickItem* const loader = findItem(pane, QStringLiteral("tab-extension-builtin-loader"));
    return loader ? loader->property("item").value<QQuickItem*>() : nullptr;
}

} // namespace

class TabBuildLog : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int builds MEMBER builds NOTIFY buildsChanged)
public:
    int builds = 0;
Q_SIGNALS:
    void buildsChanged();
};

class TestTabExtensionSlot : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        writeQml(QStringLiteral("ExtTab.qml"),
                 "import QtQuick\n"
                 "Item { required property QtObject domain; property QtObject settingsApp;\n"
                 "       Component.onCompleted: buildLog.builds += 1\n"
                 "       implicitHeight: 40 }\n");
        writeQml(QStringLiteral("HiddenTab.qml"),
                 "import QtQuick\n"
                 "Item { required property QtObject domain; property bool sectionShown: false; implicitHeight: 30 }\n");
        writeQml(QStringLiteral("BuiltInUrlTab.qml"),
                 "import QtQuick\n"
                 "Item { property QtObject settingsApp; property string tag: \"\";\n"
                 "       Component.onCompleted: buildLog.builds += 1\n"
                 "       implicitHeight: 50 }\n");
        writeQml(QStringLiteral("AnchoredExtTab.qml"),
                 "import QtQuick\n"
                 "import org.phosphor.control\n"
                 "Column {\n"
                 "    required property QtObject domain\n"
                 "    property QtObject settingsApp\n"
                 "    SettingsRow { title: \"Resolution\"; searchAnchor: \"host:resolution\" }\n"
                 "}\n");
        writeQml(QStringLiteral("TallTab.qml"),
                 "import QtQuick\n"
                 "Item { required property QtObject domain; property QtObject settingsApp; implicitHeight: 1400 }\n");
        writeQml(QStringLiteral("CollapsedCardTab.qml"),
                 "import QtQuick\n"
                 "import QtQuick.Layouts\n"
                 "import org.phosphor.control\n"
                 "ColumnLayout {\n"
                 "    required property QtObject domain\n"
                 "    property QtObject settingsApp\n"
                 "    SettingsCard {\n"
                 "        objectName: \"tab-collapsed-card\"\n"
                 "        headerText: \"Hidden section\"\n"
                 "        collapsible: true\n"
                 "        initiallyCollapsed: true\n"
                 "        contentItem: ColumnLayout {\n"
                 "            SettingsRow {\n"
                 "                objectName: \"tab-deep-row\"\n"
                 "                title: \"Deep setting\"\n"
                 "                searchAnchor: \"short:deep\"\n"
                 "            }\n"
                 "        }\n"
                 "    }\n"
                 "}\n");
    }

    void init()
    {
        QTest::failOnWarning(
            QRegularExpression(QStringLiteral("(\\.(qml|js)|<Unknown File>):\\d+|TypeError|injectIfAssignable")));
        m_controller = std::make_unique<ApplicationController>();
        m_controller->registerPage(new SimplePage(QStringLiteral("placement:screens"), m_controller.get()), QString(),
                                   QStringLiteral("Screens"),
                                   QUrl::fromLocalFile(qml(QStringLiteral("BuiltInUrlTab.qml"))));
        m_listed.clear();
        m_buildLog.builds = 0;
        QVERIFY(
            m_controller->setExtensionProvider(m_controller.get(), [this](const QString& pageId, const QString& slot) {
                return pageId == QLatin1String("placement:screens") && slot == QLatin1String("tabs") ? m_listed
                                                                                                     : QVariantList();
            }));
    }

    void cleanup()
    {
        m_root.reset();
        m_engine.reset();
        m_controller.reset();
    }

    void showsExtensionTabsAndSwitchesActiveTab()
    {
        m_listed = {
            extTab(QStringLiteral("moda:snapping"), QStringLiteral("moda"), QStringLiteral("Snapping"),
                   QStringLiteral("view-grid"), 10, QStringLiteral("ExtTab.qml")),
            extTab(QStringLiteral("modb:tiling"), QStringLiteral("modb"), QStringLiteral("Tiling"),
                   QStringLiteral("view-columns"), 20, QStringLiteral("ExtTab.qml")),
            failedTab(QStringLiteral("modc:broken"), QStringLiteral("modc"), QStringLiteral("Broken"), 30,
                      QStringLiteral("module failed to load")),
        };

        QQuickItem* const slot = createSlot(m_controller.get());
        QVERIFY(slot);
        QVERIFY(slot->isVisible());
        QCOMPARE(slot->property("count").toInt(), 3);
        QCOMPARE(slot->property("extensionCount").toInt(), 3);
        QCOMPARE(slot->property("shownCount").toInt(), 3);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("moda:snapping"));
        QCOMPARE(slot->property("currentIndex").toInt(), 0);
        QCOMPARE(slot->property("tabBarVisible").toBool(), true);

        QQuickItem* const firstPane = findItem(slot, QStringLiteral("tab-extension-pane:moda:snapping"));
        QQuickItem* const secondPane = findItem(slot, QStringLiteral("tab-extension-pane:modb:tiling"));
        QQuickItem* const brokenPane = findItem(slot, QStringLiteral("tab-extension-pane:modc:broken"));
        QVERIFY(firstPane && secondPane && brokenPane);
        QVERIFY(firstPane->isVisible());
        QVERIFY(!secondPane->isVisible());
        QVERIFY(!brokenPane->isVisible());

        // Caption is hidden by default in tab bodies.
        QQuickItem* const caption = findItem(firstPane, QStringLiteral("module-extension-caption"));
        QVERIFY(caption);
        QVERIFY(!caption->isVisible());

        QQuickItem* const loaded = loadedExtensionSection(firstPane);
        QVERIFY(loaded);
        QCOMPARE(loaded->property("domain").value<QObject*>(), &m_domain);
        QCOMPARE(loaded->property("settingsApp").value<QObject*>(), m_controller.get());

        QQuickItem* const firstButton = findItem(slot, QStringLiteral("tab-extension-button:moda:snapping"));
        QVERIFY(firstButton);
        QCOMPARE(firstButton->property("text").toString(), QStringLiteral("Snapping"));
        QCOMPARE(firstButton->property("iconName").toString(), QStringLiteral("view-grid"));
        QCOMPARE(firstButton->property("checked").toBool(), true);

        QSignalSpy activatedSpy(slot, SIGNAL(tabActivated(QString)));
        bool ok = false;
        QVERIFY(QMetaObject::invokeMethod(slot, "selectTab", Q_RETURN_ARG(bool, ok),
                                          Q_ARG(QString, QStringLiteral("modb:tiling"))));
        QVERIFY(ok);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modb:tiling"));
        QCOMPARE(slot->property("currentIndex").toInt(), 1);
        QCOMPARE(activatedSpy.count(), 1);
        QCOMPARE(activatedSpy.first().first().toString(), QStringLiteral("modb:tiling"));
        QVERIFY(!firstPane->isVisible());
        QVERIFY(secondPane->isVisible());

        // Selecting a failed tab shows its error card.
        QVERIFY(QMetaObject::invokeMethod(slot, "selectTab", Q_RETURN_ARG(bool, ok),
                                          Q_ARG(QString, QStringLiteral("modc:broken"))));
        QVERIFY(ok);
        QVERIFY(brokenPane->isVisible());
        QQuickItem* const errorCard = findItem(brokenPane, QStringLiteral("module-extension-error"));
        QVERIFY(errorCard && errorCard->isVisible());
        // Its button has the text of the host for a page of the host.
        QObject* const open = brokenPane->findChild<QObject*>(QStringLiteral("module-extension-open-module"));
        QVERIFY(open);
        QCOMPARE(open->property("text").toString(), QStringLiteral("Open Module Page"));
        QVariantMap toHost = m_listed.last().toMap();
        toHost.insert(QStringLiteral("modulePageAction"), QStringLiteral("Open About"));
        m_listed.last() = toHost;
        m_controller->notifyExtensionsChanged(QStringLiteral("placement:screens"));
        QTRY_COMPARE(open->property("text").toString(), QStringLiteral("Open About"));

        // Selecting an unknown tab returns false and leaves currentTabId alone.
        QVERIFY(QMetaObject::invokeMethod(slot, "selectTab", Q_RETURN_ARG(bool, ok),
                                          Q_ARG(QString, QStringLiteral("does:not-exist"))));
        QVERIFY(!ok);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modc:broken"));
    }

    void mergesBuiltInAndExtensionTabsAndKeepsStayingDelegatesAlive()
    {
        m_listed = {
            extTab(QStringLiteral("host:size"), QStringLiteral("host"), QStringLiteral("Size and position"),
                   QStringLiteral("transform-scale"), 10, QStringLiteral("ExtTab.qml")),
        };

        QQmlComponent component(makeEngine());
        const QByteArray qmlSrc =
            "import QtQuick\n"
            "import org.phosphor.control\n"
            "Item {\n"
            "    required property ApplicationController settingsApp\n"
            "    required property url builtInUrl\n"
            "    property alias slot: tabSlot\n"
            "    Component {\n"
            "        id: inlineTab\n"
            "        Item { property QtObject settingsApp; property string note: \"\"; implicitHeight: 25 }\n"
            "    }\n"
            "    TabExtensionSlot {\n"
            "        id: tabSlot\n"
            "        width: 400\n"
            "        settingsApp: parent.settingsApp\n"
            "        pageId: \"placement:screens\"\n"
            "        slot: \"tabs\"\n"
            "        builtInTabs: [\n"
            "            { id: \"assignments\", name: \"Assignments\", order: 0, component: inlineTab,\n"
            "              properties: { note: \"inline-ok\" } },\n"
            "            { id: \"virtual\", name: \"Virtual screens\", order: 20, source: parent.builtInUrl,\n"
            "              properties: { tag: \"url-ok\" } }\n"
            "        ]\n"
            "    }\n"
            "}\n";
        component.setData(qmlSrc, QUrl());
        m_root.reset(component.createWithInitialProperties(
            {{QStringLiteral("settingsApp"), QVariant::fromValue<QObject*>(m_controller.get())},
             {QStringLiteral("builtInUrl"), QUrl::fromLocalFile(qml(QStringLiteral("BuiltInUrlTab.qml")))}}));
        QVERIFY2(m_root, qPrintable(component.errorString()));
        QQuickItem* const rootItem = placeOnPage(m_root.get());
        QVERIFY(rootItem);
        QQuickItem* const slot = rootItem->property("slot").value<QQuickItem*>();
        QVERIFY(slot);

        QCOMPARE(slot->property("count").toInt(), 3);
        QCOMPARE(slot->property("extensionCount").toInt(), 1);
        QCOMPARE(slot->property("shownCount").toInt(), 3);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("assignments"));

        QQuickItem* const assignPane = findItem(slot, QStringLiteral("tab-extension-pane:assignments"));
        QQuickItem* const sizePane = findItem(slot, QStringLiteral("tab-extension-pane:host:size"));
        QQuickItem* const virtualPane = findItem(slot, QStringLiteral("tab-extension-pane:virtual"));
        QVERIFY(assignPane && sizePane && virtualPane);

        const QPointer<QQuickItem> inlineItem = loadedBuiltInItem(assignPane);
        const QPointer<QQuickItem> urlItem = loadedBuiltInItem(virtualPane);
        const QPointer<QQuickItem> extItem = loadedExtensionSection(sizePane);
        QVERIFY(inlineItem && urlItem && extItem);
        QCOMPARE(inlineItem->property("note").toString(), QStringLiteral("inline-ok"));
        QCOMPARE(inlineItem->property("settingsApp").value<QObject*>(), m_controller.get());
        QCOMPARE(urlItem->property("tag").toString(), QStringLiteral("url-ok"));
        QCOMPARE(urlItem->property("settingsApp").value<QObject*>(), m_controller.get());

        // Adding another extension tab must NOT rebuild staying built-in or extension delegates.
        m_listed.append(extTab(QStringLiteral("host:extra"), QStringLiteral("host"), QStringLiteral("Extra"), QString(),
                               30, QStringLiteral("ExtTab.qml")));
        m_controller->notifyExtensionsChanged(QStringLiteral("placement:screens"));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        QCOMPARE(slot->property("count").toInt(), 4);
        QVERIFY2(inlineItem, "staying inline built-in tab was rebuilt");
        QVERIFY2(urlItem, "staying URL built-in tab was rebuilt");
        QVERIFY2(extItem, "staying extension tab was rebuilt");
    }

    void hidesTabBarWhenSingleAndHidesSlotWhenEmpty()
    {
        m_listed = {
            extTab(QStringLiteral("moda:only"), QStringLiteral("moda"), QStringLiteral("Only"), QString(), 0,
                   QStringLiteral("ExtTab.qml")),
        };
        QQuickItem* const slot = createSlot(m_controller.get(), true);
        QVERIFY(slot);
        QVERIFY(slot->isVisible());
        QCOMPARE(slot->property("shownCount").toInt(), 1);
        QCOMPARE(slot->property("tabBarVisible").toBool(), false);
        QQuickItem* const tabBar = findItem(slot, QStringLiteral("tab-extension-bar"));
        QVERIFY(tabBar && !tabBar->isVisible());

        // Second tab makes the tab bar appear.
        m_listed.append(extTab(QStringLiteral("modb:second"), QStringLiteral("modb"), QStringLiteral("Second"),
                               QString(), 10, QStringLiteral("ExtTab.qml")));
        m_controller->notifyExtensionsChanged(QStringLiteral("placement:screens"));
        QCOMPARE(slot->property("shownCount").toInt(), 2);
        QCOMPARE(slot->property("tabBarVisible").toBool(), true);
        QVERIFY(tabBar->isVisible());

        // Removing all tabs hides the whole slot and clears currentTabId.
        m_listed.clear();
        m_controller->notifyExtensionsChanged(QStringLiteral("placement:screens"));
        QCOMPARE(slot->property("shownCount").toInt(), 0);
        QCOMPARE(slot->property("currentIndex").toInt(), -1);
        QCOMPARE(slot->property("currentTabId").toString(), QString());
        QVERIFY(!slot->isVisible());
    }

    void hidesTabWhenSectionShownIsFalseAndFallsBack()
    {
        m_listed = {
            extTab(QStringLiteral("moda:hidden"), QStringLiteral("moda"), QStringLiteral("Conditional"), QString(), 0,
                   QStringLiteral("HiddenTab.qml")),
            extTab(QStringLiteral("modb:visible"), QStringLiteral("modb"), QStringLiteral("Always"), QString(), 10,
                   QStringLiteral("ExtTab.qml")),
        };

        QQuickItem* const slot = createSlot(m_controller.get());
        QVERIFY(slot);
        QCOMPARE(slot->property("count").toInt(), 2);
        QCOMPARE(slot->property("shownCount").toInt(), 1);
        // Active tab skips the hidden first tab and picks the shown one.
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modb:visible"));

        QQuickItem* const hiddenButton = findItem(slot, QStringLiteral("tab-extension-button:moda:hidden"));
        QQuickItem* const visibleButton = findItem(slot, QStringLiteral("tab-extension-button:modb:visible"));
        QVERIFY(hiddenButton && !hiddenButton->isVisible());
        QVERIFY(visibleButton && visibleButton->isVisible());

        // Flipping sectionShown to true makes the tab button show and selectable.
        QQuickItem* const hiddenPane = findItem(slot, QStringLiteral("tab-extension-pane:moda:hidden"));
        QQuickItem* const hiddenSection = loadedExtensionSection(hiddenPane);
        QVERIFY(hiddenSection);
        hiddenSection->setProperty("sectionShown", true);
        QCOMPARE(slot->property("shownCount").toInt(), 2);
        QVERIFY(hiddenButton->isVisible());

        bool ok = false;
        QVERIFY(QMetaObject::invokeMethod(slot, "selectTab", Q_RETURN_ARG(bool, ok),
                                          Q_ARG(QString, QStringLiteral("moda:hidden"))));
        QVERIFY(ok);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("moda:hidden"));

        // Flipping sectionShown back to false falls back to the remaining shown tab.
        hiddenSection->setProperty("sectionShown", false);
        QCOMPARE(slot->property("shownCount").toInt(), 1);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modb:visible"));
    }

    void lateSettingsAppPopulatesExtensionsAndInjectsBuiltIn()
    {
        m_listed = {
            extTab(QStringLiteral("host:size"), QStringLiteral("host"), QStringLiteral("Size"), QString(), 10,
                   QStringLiteral("ExtTab.qml")),
        };

        QQmlComponent component(makeEngine());
        component.setData(
            "import QtQuick\n"
            "import org.phosphor.control\n"
            "TabExtensionSlot {\n"
            "    width: 400\n"
            "    pageId: \"placement:screens\"\n"
            "    slot: \"tabs\"\n"
            "    builtInTabs: [ { id: \"core\", name: \"Core\", order: 0, source: builtInUrl } ]\n"
            "}\n",
            QUrl());
        m_engine->rootContext()->setContextProperty(QStringLiteral("builtInUrl"),
                                                    QUrl::fromLocalFile(qml(QStringLiteral("BuiltInUrlTab.qml"))));
        m_root.reset(component.createWithInitialProperties(
            {{QStringLiteral("settingsApp"), QVariant::fromValue<ApplicationController*>(nullptr)}}));
        QVERIFY2(m_root, qPrintable(component.errorString()));
        QQuickItem* const slot = placeOnPage(m_root.get());
        QVERIFY(slot);
        QCOMPARE(slot->property("count").toInt(), 1);
        QCOMPARE(slot->property("extensionCount").toInt(), 0);
        QQuickItem* const corePane = findItem(slot, QStringLiteral("tab-extension-pane:core"));
        QQuickItem* const coreItem = loadedBuiltInItem(corePane);
        QVERIFY(coreItem);
        QCOMPARE(coreItem->property("settingsApp").value<QObject*>(), nullptr);

        slot->setProperty("settingsApp", QVariant::fromValue<ApplicationController*>(m_controller.get()));
        QCOMPARE(slot->property("count").toInt(), 2);
        QCOMPARE(slot->property("extensionCount").toInt(), 1);
        QCOMPARE(coreItem->property("settingsApp").value<QObject*>(), m_controller.get());
    }

    void revealAnchorInSettingsFlickableActivatesInactiveTab()
    {
        m_listed = {
            extTab(QStringLiteral("moda:first"), QStringLiteral("moda"), QStringLiteral("First"), QString(), 0,
                   QStringLiteral("ExtTab.qml")),
            extTab(QStringLiteral("host:size"), QStringLiteral("host"), QStringLiteral("Size and position"), QString(),
                   10, QStringLiteral("AnchoredExtTab.qml")),
        };

        QQmlComponent component(makeEngine());
        component.setData(
            "import QtQuick\n"
            "import QtQuick.Layouts\n"
            "import org.phosphor.control\n"
            "SettingsFlickable {\n"
            "    id: flick\n"
            "    required property ApplicationController settingsApp\n"
            "    property alias slot: tabSlot\n"
            "    width: 500\n"
            "    height: 400\n"
            "    contentWidth: width\n"
            "    contentHeight: col.implicitHeight\n"
            "    ColumnLayout {\n"
            "        id: col\n"
            "        width: flick.width\n"
            "        TabExtensionSlot {\n"
            "            id: tabSlot\n"
            "            Layout.fillWidth: true\n"
            "            settingsApp: flick.settingsApp\n"
            "            pageId: \"placement:screens\"\n"
            "            slot: \"tabs\"\n"
            "        }\n"
            "    }\n"
            "}\n",
            QUrl());
        m_root.reset(component.createWithInitialProperties(
            {{QStringLiteral("settingsApp"), QVariant::fromValue<QObject*>(m_controller.get())}}));
        QVERIFY2(m_root, qPrintable(component.errorString()));
        QQuickItem* const flick = placeOnPage(m_root.get());
        QVERIFY(flick);
        QQuickItem* const slot = flick->property("slot").value<QQuickItem*>();
        QVERIFY(slot);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("moda:first"));

        // Let deferred search anchor registrations settle.
        QCoreApplication::processEvents();

        // Revealing an anchor inside the inactive second tab switches to it.
        QVERIFY(QMetaObject::invokeMethod(flick, "revealAnchor", Q_ARG(QVariant, QStringLiteral("host:resolution"))));
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("host:size"));
    }

    void togglingTitleOrEnabledDoesNotRebuildBuiltInUrlTab()
    {
        QQmlComponent component(makeEngine());
        component.setData(
            "import QtQuick\n"
            "import org.phosphor.control\n"
            "Item {\n"
            "    required property ApplicationController settingsApp\n"
            "    required property url builtInUrl\n"
            "    property string tabTitle: \"Virtual screens\"\n"
            "    property bool secondEnabled: true\n"
            "    property string inlineNote: \"v1\"\n"
            "    property alias slot: tabSlot\n"
            "    Component {\n"
            "        id: inlineTab\n"
            "        Item { property QtObject settingsApp; property string note: \"\"; implicitHeight: 25 }\n"
            "    }\n"
            "    TabExtensionSlot {\n"
            "        id: tabSlot\n"
            "        width: 400\n"
            "        settingsApp: parent.settingsApp\n"
            "        pageId: \"placement:screens\"\n"
            "        slot: \"tabs\"\n"
            "        builtInTabs: [\n"
            "            { tabId: \"inline\", title: \"Inline\", order: 0, tabComponent: inlineTab,\n"
            "              initialProperties: { note: parent.inlineNote } },\n"
            "            { tabId: \"virtual\", title: parent.tabTitle, order: 10, qmlSource: parent.builtInUrl,\n"
            "              tabEnabled: parent.secondEnabled, initialProperties: { tag: \"keep-me\" } }\n"
            "        ]\n"
            "    }\n"
            "}\n",
            QUrl());
        m_root.reset(component.createWithInitialProperties(
            {{QStringLiteral("settingsApp"), QVariant::fromValue<QObject*>(m_controller.get())},
             {QStringLiteral("builtInUrl"), QUrl::fromLocalFile(qml(QStringLiteral("BuiltInUrlTab.qml")))}}));
        QVERIFY2(m_root, qPrintable(component.errorString()));
        QQuickItem* const rootItem = placeOnPage(m_root.get());
        QVERIFY(rootItem);
        QQuickItem* const slot = rootItem->property("slot").value<QQuickItem*>();
        QVERIFY(slot);

        QQuickItem* const inlinePane = findItem(slot, QStringLiteral("tab-extension-pane:inline"));
        QQuickItem* const virtualPane = findItem(slot, QStringLiteral("tab-extension-pane:virtual"));
        QVERIFY(inlinePane && virtualPane);
        const QPointer<QQuickItem> inlineItem = loadedBuiltInItem(inlinePane);
        const QPointer<QQuickItem> urlItem = loadedBuiltInItem(virtualPane);
        QVERIFY(inlineItem && urlItem);
        QCOMPARE(m_buildLog.builds, 1);

        // Changing title and tabEnabled must NOT rebuild the URL built-in tab.
        rootItem->setProperty("tabTitle", QStringLiteral("Virtual screens renamed"));
        rootItem->setProperty("secondEnabled", false);
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY2(urlItem, "URL built-in tab was destroyed on title/tabEnabled update");
        QCOMPARE(m_buildLog.builds, 1);

        // Updating initialProperties on a Component built-in tab re-injects without rebuilding.
        rootItem->setProperty("inlineNote", QStringLiteral("v2"));
        QTRY_COMPARE(inlineItem->property("note").toString(), QStringLiteral("v2"));
        QVERIFY2(inlineItem, "inline Component built-in tab was destroyed on initialProperties update");
    }

    void preservesDeclarativeCurrentTabId()
    {
        m_listed = {
            extTab(QStringLiteral("moda:first"), QStringLiteral("moda"), QStringLiteral("First"), QString(), 0,
                   QStringLiteral("ExtTab.qml")),
            extTab(QStringLiteral("modb:second"), QStringLiteral("modb"), QStringLiteral("Second"), QString(), 10,
                   QStringLiteral("ExtTab.qml")),
        };

        QQmlComponent component(makeEngine());
        component.setData(
            "import org.phosphor.control\n"
            "TabExtensionSlot {\n"
            "    width: 400\n"
            "    pageId: \"placement:screens\"\n"
            "    slot: \"tabs\"\n"
            "    currentTabId: \"modb:second\"\n"
            "}\n",
            QUrl());
        m_root.reset(component.createWithInitialProperties(
            {{QStringLiteral("settingsApp"), QVariant::fromValue<QObject*>(m_controller.get())}}));
        QVERIFY2(m_root, qPrintable(component.errorString()));
        QQuickItem* const slot = placeOnPage(m_root.get());
        QVERIFY(slot);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modb:second"));
        QCOMPARE(slot->property("currentIndex").toInt(), 1);
    }

    void clickingActiveTabKeepsItChecked()
    {
        m_listed = {
            extTab(QStringLiteral("moda:first"), QStringLiteral("moda"), QStringLiteral("First"), QString(), 0,
                   QStringLiteral("ExtTab.qml")),
            extTab(QStringLiteral("modb:second"), QStringLiteral("modb"), QStringLiteral("Second"), QString(), 10,
                   QStringLiteral("ExtTab.qml")),
        };

        QQmlComponent component(makeEngine());
        component.setData(
            "import QtQuick\n"
            "import org.phosphor.control\n"
            "Window {\n"
            "    id: win\n"
            "    required property ApplicationController settingsApp\n"
            "    property alias slot: tabSlot\n"
            "    width: 500\n"
            "    height: 300\n"
            "    visible: true\n"
            "    TabExtensionSlot {\n"
            "        id: tabSlot\n"
            "        width: win.width\n"
            "        settingsApp: win.settingsApp\n"
            "        pageId: \"placement:screens\"\n"
            "        slot: \"tabs\"\n"
            "    }\n"
            "}\n",
            QUrl());
        m_root.reset(component.createWithInitialProperties(
            {{QStringLiteral("settingsApp"), QVariant::fromValue<QObject*>(m_controller.get())}}));
        QVERIFY2(m_root, qPrintable(component.errorString()));
        auto* const window = qobject_cast<QQuickWindow*>(m_root.get());
        QVERIFY(window);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QQuickItem* const slot = window->property("slot").value<QQuickItem*>();
        QVERIFY(slot);
        QQuickItem* const firstBtn = findItem(slot, QStringLiteral("tab-extension-button:moda:first"));
        QQuickItem* const secondBtn = findItem(slot, QStringLiteral("tab-extension-button:modb:second"));
        QVERIFY(firstBtn && secondBtn);
        QTRY_VERIFY(firstBtn->width() > 0 && firstBtn->height() > 0);
        QCOMPARE(firstBtn->property("checked").toBool(), true);
        QCOMPARE(secondBtn->property("checked").toBool(), false);

        // Clicking the already-active tab keeps checked === true.
        const QPoint firstCenter =
            firstBtn->mapToScene(QPointF(firstBtn->width() / 2.0, firstBtn->height() / 2.0)).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, firstCenter);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("moda:first"));
        QCOMPARE(firstBtn->property("checked").toBool(), true);

        // Pressing Space on the focused active tab also keeps checked === true.
        firstBtn->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(firstBtn->property("checked").toBool(), true);

        // Clicking the second tab switches cleanly, and programmatic selectTab switches back.
        const QPoint secondCenter =
            secondBtn->mapToScene(QPointF(secondBtn->width() / 2.0, secondBtn->height() / 2.0)).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, secondCenter);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modb:second"));
        QCOMPARE(firstBtn->property("checked").toBool(), false);
        QCOMPARE(secondBtn->property("checked").toBool(), true);

        bool ok = false;
        QVERIFY(QMetaObject::invokeMethod(slot, "selectTab", Q_RETURN_ARG(bool, ok),
                                          Q_ARG(QString, QStringLiteral("moda:first"))));
        QVERIFY(ok);
        QCOMPARE(firstBtn->property("checked").toBool(), true);
        QCOMPARE(secondBtn->property("checked").toBool(), false);
    }

    void recoversFocusOnHideUnloadAndSingleTabBarHide()
    {
        m_listed = {
            extTab(QStringLiteral("moda:hideable"), QStringLiteral("moda"), QStringLiteral("Hideable"), QString(), 0,
                   QStringLiteral("HiddenTab.qml")),
            extTab(QStringLiteral("modb:second"), QStringLiteral("modb"), QStringLiteral("Second"), QString(), 10,
                   QStringLiteral("ExtTab.qml")),
            extTab(QStringLiteral("modc:third"), QStringLiteral("modc"), QStringLiteral("Third"), QString(), 20,
                   QStringLiteral("ExtTab.qml")),
        };

        QQmlComponent component(makeEngine());
        component.setData(
            "import QtQuick\n"
            "import org.phosphor.control\n"
            "Window {\n"
            "    id: win\n"
            "    required property ApplicationController settingsApp\n"
            "    property bool hideSingle: false\n"
            "    property alias slot: tabSlot\n"
            "    width: 500\n"
            "    height: 300\n"
            "    visible: true\n"
            "    TabExtensionSlot {\n"
            "        id: tabSlot\n"
            "        width: win.width\n"
            "        settingsApp: win.settingsApp\n"
            "        pageId: \"placement:screens\"\n"
            "        slot: \"tabs\"\n"
            "        hideTabBarWhenSingle: win.hideSingle\n"
            "    }\n"
            "}\n",
            QUrl());
        m_root.reset(component.createWithInitialProperties(
            {{QStringLiteral("settingsApp"), QVariant::fromValue<QObject*>(m_controller.get())}}));
        QVERIFY2(m_root, qPrintable(component.errorString()));
        auto* const window = qobject_cast<QQuickWindow*>(m_root.get());
        QVERIFY(window);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QQuickItem* const slot = window->property("slot").value<QQuickItem*>();
        QVERIFY(slot);
        QQuickItem* const hideablePane = findItem(slot, QStringLiteral("tab-extension-pane:moda:hideable"));
        QQuickItem* const hideableSection = loadedExtensionSection(hideablePane);
        QVERIFY(hideableSection);
        hideableSection->setProperty("sectionShown", true);

        QQuickItem* const hideableBtn = findItem(slot, QStringLiteral("tab-extension-button:moda:hideable"));
        QQuickItem* const secondBtn = findItem(slot, QStringLiteral("tab-extension-button:modb:second"));
        QQuickItem* const thirdBtn = findItem(slot, QStringLiteral("tab-extension-button:modc:third"));
        QVERIFY(hideableBtn && secondBtn && thirdBtn);

        // 1. Focusing hideable tab and setting sectionShown = false moves focus to fallback TabButton.
        bool ok = false;
        QVERIFY(QMetaObject::invokeMethod(slot, "selectTab", Q_RETURN_ARG(bool, ok),
                                          Q_ARG(QString, QStringLiteral("moda:hideable"))));
        QVERIFY(ok);
        hideableBtn->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(hideableBtn->hasActiveFocus());

        hideableSection->setProperty("sectionShown", false);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modb:second"));
        QVERIFY2(secondBtn->hasActiveFocus(), "focus did not move to fallback button when sectionShown became false");

        // 2. Dynamically unloading the focused tab moves focus to the remaining TabButton.
        m_listed.removeAt(1); // remove modb:second
        m_controller->notifyExtensionsChanged(QStringLiteral("placement:screens"));
        QCoreApplication::processEvents();
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modc:third"));
        QVERIFY2(thirdBtn->hasActiveFocus(), "focus did not move to fallback button on dynamic unload");

        // 3. With hideTabBarWhenSingle: true, going 2 -> 1 moves focus to the remaining active pane (or slot).
        hideableSection->setProperty("sectionShown", true);
        window->setProperty("hideSingle", true);
        QCOMPARE(slot->property("tabBarVisible").toBool(), true);
        thirdBtn->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(thirdBtn->hasActiveFocus());

        m_listed.removeAt(0); // remove moda:hideable, leaving only modc:third
        m_controller->notifyExtensionsChanged(QStringLiteral("placement:screens"));
        QCoreApplication::processEvents();
        QCOMPARE(slot->property("tabBarVisible").toBool(), false);
        QQuickItem* const thirdPane = findItem(slot, QStringLiteral("tab-extension-pane:modc:third"));
        QVERIFY(thirdPane);
        QVERIFY2(thirdPane->hasActiveFocus() || slot->hasActiveFocus(),
                 "focus was dropped when hideTabBarWhenSingle hid the tab bar");

        // 4. With a single shown tab, toggling hideTabBarWhenSingle from false to true while its button has
        // activeFocus transfers focus to the active pane (or slot).
        window->setProperty("hideSingle", false);
        QCOMPARE(slot->property("shownCount").toInt(), 1);
        QCOMPARE(slot->property("tabBarVisible").toBool(), true);
        QQuickItem* const singleThirdBtn = findItem(slot, QStringLiteral("tab-extension-button:modc:third"));
        QVERIFY(singleThirdBtn);
        singleThirdBtn->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(singleThirdBtn->hasActiveFocus());

        window->setProperty("hideSingle", true);
        QCoreApplication::processEvents();
        QCOMPARE(slot->property("tabBarVisible").toBool(), false);
        QVERIFY(!singleThirdBtn->hasActiveFocus());
        QVERIFY2(thirdPane->hasActiveFocus() || slot->hasActiveFocus(),
                 "focus was dropped when toggling hideTabBarWhenSingle to true on a single tab");
    }

    void keyboardNavigationSupportsArrowsHomeEndRtlAndVisualFocus()
    {
        m_listed = {
            extTab(QStringLiteral("moda:first"), QStringLiteral("moda"), QStringLiteral("First"), QString(), 0,
                   QStringLiteral("ExtTab.qml")),
            extTab(QStringLiteral("modb:second"), QStringLiteral("modb"), QStringLiteral("Second"), QString(), 10,
                   QStringLiteral("ExtTab.qml")),
            extTab(QStringLiteral("modc:third"), QStringLiteral("modc"), QStringLiteral("Third"), QString(), 20,
                   QStringLiteral("ExtTab.qml")),
        };

        QQmlComponent component(makeEngine());
        component.setData(
            "import QtQuick\n"
            "import org.phosphor.control\n"
            "Window {\n"
            "    id: win\n"
            "    required property ApplicationController settingsApp\n"
            "    property bool rtl: false\n"
            "    property alias slot: tabSlot\n"
            "    width: 500\n"
            "    height: 300\n"
            "    visible: true\n"
            "    TabExtensionSlot {\n"
            "        id: tabSlot\n"
            "        width: win.width\n"
            "        LayoutMirroring.enabled: win.rtl\n"
            "        LayoutMirroring.childrenInherit: true\n"
            "        settingsApp: win.settingsApp\n"
            "        pageId: \"placement:screens\"\n"
            "        slot: \"tabs\"\n"
            "    }\n"
            "}\n",
            QUrl());
        m_root.reset(component.createWithInitialProperties(
            {{QStringLiteral("settingsApp"), QVariant::fromValue<QObject*>(m_controller.get())}}));
        QVERIFY2(m_root, qPrintable(component.errorString()));
        auto* const window = qobject_cast<QQuickWindow*>(m_root.get());
        QVERIFY(window);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QQuickItem* const slot = window->property("slot").value<QQuickItem*>();
        QVERIFY(slot);
        QQuickItem* const firstBtn = findItem(slot, QStringLiteral("tab-extension-button:moda:first"));
        QQuickItem* const secondBtn = findItem(slot, QStringLiteral("tab-extension-button:modb:second"));
        QQuickItem* const thirdBtn = findItem(slot, QStringLiteral("tab-extension-button:modc:third"));
        QVERIFY(firstBtn && secondBtn && thirdBtn);

        firstBtn->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(firstBtn->hasActiveFocus());

        // LTR: Right -> second, End -> third, Home -> first, Left wraps -> third.
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modb:second"));
        QVERIFY(secondBtn->hasActiveFocus());
        QVERIFY(secondBtn->property("visualFocus").toBool());

        QTest::keyClick(window, Qt::Key_End);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modc:third"));
        QVERIFY(thirdBtn->hasActiveFocus());
        QVERIFY(thirdBtn->property("visualFocus").toBool());

        QTest::keyClick(window, Qt::Key_Home);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("moda:first"));
        QVERIFY(firstBtn->hasActiveFocus());
        QVERIFY(firstBtn->property("visualFocus").toBool());

        QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modc:third"));
        QVERIFY(thirdBtn->hasActiveFocus());
        QVERIFY(thirdBtn->property("visualFocus").toBool());

        // RTL: Left moves forward (0 -> 1) and Right moves backward (1 -> 0).
        window->setProperty("rtl", true);
        QTest::keyClick(window, Qt::Key_Home);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("moda:first"));

        QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modb:second"));
        QVERIFY(secondBtn->hasActiveFocus());
        QVERIFY(secondBtn->property("visualFocus").toBool());

        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("moda:first"));
        QVERIFY(firstBtn->hasActiveFocus());
        QVERIFY(firstBtn->property("visualFocus").toBool());
    }

    void rejectsDisabledTabsWhenAnEnabledTabExists()
    {
        QQmlComponent component(makeEngine());
        component.setData(
            "import QtQuick\n"
            "import org.phosphor.control\n"
            "Item {\n"
            "    required property ApplicationController settingsApp\n"
            "    property bool firstEnabled: true\n"
            "    property alias slot: tabSlot\n"
            "    Component {\n"
            "        id: bodyComp\n"
            "        Item { objectName: \"inner-child\"; implicitHeight: 20 }\n"
            "    }\n"
            "    TabExtensionSlot {\n"
            "        id: tabSlot\n"
            "        width: 400\n"
            "        settingsApp: parent.settingsApp\n"
            "        pageId: \"placement:screens\"\n"
            "        slot: \"tabs\"\n"
            "        builtInTabs: [\n"
            "            { tabId: \"first\", title: \"First\", order: 0, tabComponent: bodyComp, tabEnabled: "
            "parent.firstEnabled },\n"
            "            { tabId: \"second\", title: \"Second\", order: 10, tabComponent: bodyComp, tabEnabled: true "
            "}\n"
            "        ]\n"
            "    }\n"
            "}\n",
            QUrl());
        m_root.reset(component.createWithInitialProperties(
            {{QStringLiteral("settingsApp"), QVariant::fromValue<QObject*>(m_controller.get())}}));
        QVERIFY2(m_root, qPrintable(component.errorString()));
        QQuickItem* const rootItem = placeOnPage(m_root.get());
        QVERIFY(rootItem);
        QQuickItem* const slot = rootItem->property("slot").value<QQuickItem*>();
        QVERIFY(slot);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("first"));

        // Disabling the active tab falls back to the enabled tab.
        rootItem->setProperty("firstEnabled", false);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("second"));
        QCOMPARE(slot->property("currentIndex").toInt(), 1);

        // selectTab() refuses the disabled tab.
        bool ok = false;
        QVERIFY(QMetaObject::invokeMethod(slot, "selectTab", Q_RETURN_ARG(bool, ok),
                                          Q_ARG(QString, QStringLiteral("first"))));
        QVERIFY(!ok);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("second"));

        // activateTabForItem() refuses an item inside the disabled tab.
        QQuickItem* const firstPane = findItem(slot, QStringLiteral("tab-extension-pane:first"));
        QQuickItem* const firstInner = loadedBuiltInItem(firstPane);
        QVERIFY(firstInner);
        QVERIFY(QMetaObject::invokeMethod(slot, "activateTabForItem", Q_RETURN_ARG(bool, ok),
                                          Q_ARG(QQuickItem*, firstInner)));
        QVERIFY(!ok);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("second"));
    }

    void updatesCurrentIndexOnPureRowReorder()
    {
        m_listed = {
            extTab(QStringLiteral("moda:first"), QStringLiteral("moda"), QStringLiteral("First"), QString(), 0,
                   QStringLiteral("ExtTab.qml")),
            extTab(QStringLiteral("modb:second"), QStringLiteral("modb"), QStringLiteral("Second"), QString(), 10,
                   QStringLiteral("ExtTab.qml")),
            extTab(QStringLiteral("modc:third"), QStringLiteral("modc"), QStringLiteral("Third"), QString(), 20,
                   QStringLiteral("ExtTab.qml")),
        };

        QQuickItem* const slot = createSlot(m_controller.get());
        QVERIFY(slot);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("moda:first"));
        QCOMPARE(slot->property("currentIndex").toInt(), 0);

        // Pure reorder: move moda:first to the end (order 30) with no add or remove.
        m_listed = {
            extTab(QStringLiteral("moda:first"), QStringLiteral("moda"), QStringLiteral("First"), QString(), 30,
                   QStringLiteral("ExtTab.qml")),
            extTab(QStringLiteral("modb:second"), QStringLiteral("modb"), QStringLiteral("Second"), QString(), 10,
                   QStringLiteral("ExtTab.qml")),
            extTab(QStringLiteral("modc:third"), QStringLiteral("modc"), QStringLiteral("Third"), QString(), 20,
                   QStringLiteral("ExtTab.qml")),
        };
        m_controller->notifyExtensionsChanged(QStringLiteral("placement:screens"));
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("moda:first"));
        QCOMPARE(slot->property("currentIndex").toInt(), 2);
    }

    void exposesTabAccessibilityProperties()
    {
        QAccessible::setActive(true);
        m_listed = {
            extTab(QStringLiteral("moda:first"), QStringLiteral("moda"), QStringLiteral("First"), QString(), 0,
                   QStringLiteral("ExtTab.qml")),
            extTab(QStringLiteral("modb:second"), QStringLiteral("modb"), QStringLiteral("Second"), QString(), 10,
                   QStringLiteral("ExtTab.qml")),
        };

        QQuickItem* const slot = createSlot(m_controller.get());
        QVERIFY(slot);
        QQuickItem* const firstBtn = findItem(slot, QStringLiteral("tab-extension-button:moda:first"));
        QQuickItem* const secondBtn = findItem(slot, QStringLiteral("tab-extension-button:modb:second"));
        QQuickItem* const firstPane = findItem(slot, QStringLiteral("tab-extension-pane:moda:first"));
        QVERIFY(firstBtn && secondBtn && firstPane);

        QAccessibleInterface* const firstBtnA11y = QAccessible::queryAccessibleInterface(firstBtn);
        QAccessibleInterface* const secondBtnA11y = QAccessible::queryAccessibleInterface(secondBtn);
        QAccessibleInterface* const firstPaneA11y = QAccessible::queryAccessibleInterface(firstPane);
        QVERIFY(firstBtnA11y && secondBtnA11y && firstPaneA11y);

        QCOMPARE(firstBtnA11y->role(), QAccessible::PageTab);
        QVERIFY(firstBtnA11y->state().selectable);
        QVERIFY(firstBtnA11y->state().selected);
        QVERIFY(secondBtnA11y->state().selectable);
        QVERIFY(!secondBtnA11y->state().selected);
        QCOMPARE(firstPaneA11y->role(), QAccessible::Pane);
        QCOMPARE(firstPaneA11y->text(QAccessible::Name), QStringLiteral("First"));

        // Tab strip has a non-empty Accessible.name.
        QQuickItem* const tabStrip = firstBtn->parentItem();
        QVERIFY(tabStrip);
        QAccessibleInterface* const stripA11y = QAccessible::queryAccessibleInterface(tabStrip);
        QVERIFY(stripA11y);
        QCOMPARE(stripA11y->role(), QAccessible::PageTabList);
        QVERIFY(!stripA11y->text(QAccessible::Name).isEmpty());
    }

    void revealAnchorInShorterTabWithCollapsedCardSurvivesContentYClamp()
    {
        m_listed = {
            extTab(QStringLiteral("moda:tall"), QStringLiteral("moda"), QStringLiteral("Tall"), QString(), 0,
                   QStringLiteral("TallTab.qml")),
            extTab(QStringLiteral("modb:short"), QStringLiteral("modb"), QStringLiteral("Short"), QString(), 10,
                   QStringLiteral("CollapsedCardTab.qml")),
        };

        QQmlComponent component(makeEngine());
        component.setData(
            "import QtQuick\n"
            "import QtQuick.Layouts\n"
            "import org.phosphor.control\n"
            "Window {\n"
            "    required property ApplicationController settingsApp\n"
            "    property alias flick: flick\n"
            "    property alias slot: tabSlot\n"
            "    width: 500\n"
            "    height: 300\n"
            "    visible: true\n"
            "    SettingsFlickable {\n"
            "        id: flick\n"
            "        anchors.fill: parent\n"
            "        contentWidth: width\n"
            "        contentHeight: col.implicitHeight\n"
            "        ColumnLayout {\n"
            "            id: col\n"
            "            width: flick.width\n"
            "            TabExtensionSlot {\n"
            "                id: tabSlot\n"
            "                Layout.fillWidth: true\n"
            "                settingsApp: flick.Window.window.settingsApp\n"
            "                pageId: \"placement:screens\"\n"
            "                slot: \"tabs\"\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "}\n",
            QUrl());
        m_root.reset(component.createWithInitialProperties(
            {{QStringLiteral("settingsApp"), QVariant::fromValue<QObject*>(m_controller.get())}}));
        QVERIFY2(m_root, qPrintable(component.errorString()));
        auto* const window = qobject_cast<QQuickWindow*>(m_root.get());
        QVERIFY(window);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QQuickItem* const flick = window->property("flick").value<QQuickItem*>();
        QQuickItem* const slot = window->property("slot").value<QQuickItem*>();
        QVERIFY(flick && slot);
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("moda:tall"));

        QQuickItem* const card = findItem(slot, QStringLiteral("tab-collapsed-card"));
        QVERIFY(card);
        QTRY_VERIFY(card->property("collapsed").toBool());

        // Scroll far down on the tall active tab (> gridUnit).
        QTRY_VERIFY(flick->property("contentHeight").toReal() > 1000.0);
        flick->setProperty("contentY", 500.0);
        QCOMPARE(flick->property("contentY").toReal(), 500.0);

        // Let deferred anchor registrations complete.
        QCoreApplication::processEvents();

        // Reveal the anchor inside the collapsed card of the shorter inactive tab.
        // Switching tabs shrinks contentHeight and clamps contentY downward; the
        // reveal must NOT cancel or re-collapse the card.
        QVERIFY(QMetaObject::invokeMethod(flick, "revealAnchor", Q_ARG(QVariant, QStringLiteral("short:deep"))));
        QCOMPARE(slot->property("currentTabId").toString(), QStringLiteral("modb:short"));
        QTRY_VERIFY(!card->property("collapsed").toBool());
        QTRY_VERIFY(flick->property("_revealPendingItem").value<QObject*>() == nullptr);
        QVERIFY2(!card->property("collapsed").toBool(),
                 "card was re-collapsed because contentY clamp canceled the reveal");
    }

private:
    void writeQml(const QString& name, const QByteArray& body)
    {
        QFile file(m_dir.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(body);
    }

    QString qml(const QString& name) const
    {
        return m_dir.filePath(name);
    }

    QVariantMap extTab(const QString& id, const QString& moduleId, const QString& name, const QString& icon, int order,
                       const QString& file)
    {
        return {
            {QStringLiteral("id"), id},
            {QStringLiteral("moduleId"), moduleId},
            {QStringLiteral("moduleName"), moduleId},
            {QStringLiteral("name"), name},
            {QStringLiteral("icon"), icon},
            {QStringLiteral("order"), order},
            {QStringLiteral("modulePageId"), QString(moduleId + QStringLiteral(":own"))},
            {QStringLiteral("qmlSource"), QUrl::fromLocalFile(qml(file))},
            {QStringLiteral("domain"), QVariant::fromValue<QObject*>(&m_domain)},
        };
    }

    static QVariantMap failedTab(const QString& id, const QString& moduleId, const QString& name, int order,
                                 const QString& reason)
    {
        return {
            {QStringLiteral("id"), id},
            {QStringLiteral("moduleId"), moduleId},
            {QStringLiteral("moduleName"), moduleId},
            {QStringLiteral("name"), name},
            {QStringLiteral("order"), order},
            {QStringLiteral("modulePageId"), QString(moduleId + QStringLiteral(":own"))},
            {QStringLiteral("error"), reason},
            {QStringLiteral("moduleFailed"), true},
        };
    }

    QQmlEngine* makeEngine()
    {
        m_root.reset();
        m_engine = std::make_unique<QQmlEngine>();
        m_engine->rootContext()->setContextProperty(QStringLiteral("buildLog"), &m_buildLog);
        return m_engine.get();
    }

    QQuickItem* placeOnPage(QObject* root)
    {
        auto* const item = qobject_cast<QQuickItem*>(root);
        if (item) {
            item->setParentItem(&m_page);
        }
        return item;
    }

    QQuickItem* createSlot(ApplicationController* settingsApp, bool hideTabBarWhenSingle = false)
    {
        QQmlComponent component(makeEngine());
        component.setData("import org.phosphor.control\nTabExtensionSlot { width: 400 }\n", QUrl());
        m_root.reset(component.createWithInitialProperties(
            {{QStringLiteral("settingsApp"), QVariant::fromValue<QObject*>(settingsApp)},
             {QStringLiteral("pageId"), QStringLiteral("placement:screens")},
             {QStringLiteral("slot"), QStringLiteral("tabs")},
             {QStringLiteral("hideTabBarWhenSingle"), hideTabBarWhenSingle}}));
        if (!m_root) {
            qWarning().noquote() << component.errorString();
            return nullptr;
        }
        return placeOnPage(m_root.get());
    }

    QTemporaryDir m_dir;
    QObject m_domain;
    TabBuildLog m_buildLog;
    QVariantList m_listed;
    QQuickItem m_page;
    std::unique_ptr<ApplicationController> m_controller;
    std::unique_ptr<QQmlEngine> m_engine;
    std::unique_ptr<QObject> m_root;
};

QTEST_MAIN(TestTabExtensionSlot)
#include "test_tab_extension_slot.moc"
