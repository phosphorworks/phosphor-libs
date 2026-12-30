// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// The settings page kit of org.phosphor.control, through the static module:
// each part builds with no QML warning, a deep link opens every collapsed card
// around its target (a row or a card) and scrolls to it, and a card makes its
// header accessory only when it has one. Also the hold of the back and forward
// inputs of SettingsAppWindow, which a page takes while it shows a dialog of
// its own.

#include "simple_page.h"

#include <PhosphorControl/ApplicationController.h>

#include <QFile>
#include <QFont>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

namespace {

QQuickItem* findByObjectName(QQuickItem* item, const QString& name)
{
    if (!item) {
        return nullptr;
    }
    const QList<QQuickItem*> children = item->childItems();
    for (QQuickItem* child : children) {
        if (child->objectName() == name) {
            return child;
        }
        if (QQuickItem* found = findByObjectName(child, name)) {
            return found;
        }
    }
    return nullptr;
}

// A page as a control module builds it: a SettingsFlickable that holds a
// collapsed card with a row, and a card with a header accessory.
const char* const kPage = R"(
import QtQuick
import QtQuick.Layouts
import org.phosphor.control

SettingsFlickable {
    id: page
    width: 600
    height: 200
    contentHeight: column.implicitHeight

    ColumnLayout {
        id: column
        width: page.width

        Repeater {
            model: 6
            SettingsCard {
                required property int index
                headerText: "Filler " + index
                contentItem: Item { implicitHeight: 120 }
            }
        }

        SettingsCard {
            objectName: "outerCard"
            headerText: "Outer"
            collapsible: true
            initiallyCollapsed: true
            contentItem: SettingsCard {
                objectName: "collapsedCard"
                headerText: "Collapsed"
                collapsible: true
                initiallyCollapsed: true
                searchAnchor: "collapsedSection"
                contentItem: ColumnLayout {
                    SettingsRow {
                        objectName: "row"
                        title: "Row"
                        description: "A row in a collapsed card"
                        searchAnchor: "deepRow"
                        SettingsSwitch { checked: true }
                    }
                    SettingsSeparator {}
                    SettingsRow {
                        title: "Slider"
                        SettingsSlider { from: 0; to: 100; value: 40; valueSuffix: "%" }
                    }
                    SettingsRow {
                        title: "Spin box"
                        SettingsSpinBox { from: 0; to: 10; value: 4 }
                    }
                }
            }
        }

        SettingsCard {
            objectName: "accessoryCard"
            headerText: "With accessory"
            headerAccessory: Component {
                Rectangle {
                    objectName: "accessory"
                    implicitWidth: 10
                    implicitHeight: 10
                }
            }
            contentItem: ColumnLayout {
                SettingsButtonGroup { model: ["One", "Two"] }
                WideComboBox { model: ["None", "Work", "Home"] }
                ColorButton { color: "red" }
                ExpandChevron { expanded: true }
            }
        }
    }
}
)";

/// The first item below @p item whose text is @p text.
QQuickItem* findByText(QQuickItem* item, const QString& text)
{
    if (item->property("text").toString() == text) {
        return item;
    }
    const QList<QQuickItem*> children = item->childItems();
    for (QQuickItem* const child : children) {
        if (QQuickItem* const found = findByText(child, text)) {
            return found;
        }
    }
    return nullptr;
}

} // namespace

class TestSettingsKit : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("(\\.(qml|js)|<Unknown File>):\\d+")));
        QTest::failOnWarning(QRegularExpression(QStringLiteral("Both point size and pixel size set")));
    }

    void aDeepLinkOpensEveryCardAroundItsTargetAndScrollsToIt_data()
    {
        QTest::addColumn<QString>("anchor");
        QTest::addColumn<QString>("target");

        // A row in a collapsed card in a collapsed card.
        QTest::newRow("row") << QStringLiteral("deepRow") << QStringLiteral("row");
        // A collapsed card that is its own target, in a collapsed card.
        QTest::newRow("card") << QStringLiteral("collapsedSection") << QStringLiteral("collapsedCard");
    }

    void aDeepLinkOpensEveryCardAroundItsTargetAndScrollsToIt()
    {
        QFETCH(QString, anchor);
        QFETCH(QString, target);

        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(kPage, QUrl(QStringLiteral("qrc:/test/Page.qml")));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto* const page = qobject_cast<QQuickItem*>(root.get());
        QVERIFY(page);

        QQuickItem* const outer = findByObjectName(page, QStringLiteral("outerCard"));
        QVERIFY(outer);
        QQuickItem* const card = findByObjectName(page, QStringLiteral("collapsedCard"));
        QVERIFY(card);
        QQuickItem* const item = findByObjectName(page, target);
        QVERIFY(item);
        QTRY_VERIFY(outer->property("collapsed").toBool());
        QTRY_VERIFY(card->property("collapsed").toBool());
        // At rest, contentY is minus the top margin of the page.
        const qreal top = page->property("contentY").toReal();
        QVERIFY(top <= 0.0);

        QVERIFY(QMetaObject::invokeMethod(page, "revealAnchor", Q_ARG(QVariant, anchor)));

        // Wait until the reveal settles. A reveal that finds its target still
        // hidden after the expand shuts the cards again at that point, so a
        // check before it could pass on a failed reveal.
        QTRY_VERIFY(!card->property("collapsed").toBool());
        // The settle clears the pending item on both of its paths.
        QTRY_VERIFY(page->property("_revealPendingItem").value<QObject*>() == nullptr);

        // Both cards stay open: a target in an open inner card of a shut
        // outer card stays hidden.
        QVERIFY(!outer->property("collapsed").toBool());
        QVERIFY(!card->property("collapsed").toBool());
        QVERIFY(item->isVisible());
        // The scroll animation runs after the settle. The top of the target
        // ends in the viewport.
        QTRY_VERIFY(page->property("contentY").toReal() > top + 100.0);
        QTRY_VERIFY2(item->mapToItem(page, QPointF(0, 0)).y() >= 0.0
                         && item->mapToItem(page, QPointF(0, 0)).y() < page->height(),
                     qPrintable(QString::number(item->mapToItem(page, QPointF(0, 0)).y())));
    }

    /// The small text takes only its size from the desktop. An app that selects
    /// another font shows it there too.
    void theSmallTextHasTheFontOfTheApp()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import org.kde.kirigami as Kirigami
import org.phosphor.control

ApplicationWindow {
    property int smallSize: Math.max(1, Math.min(Kirigami.Theme.smallFont.pixelSize, Qt.application.font.pixelSize))

    width: 600
    height: 200
    font.family: "Test Family"

    ColumnLayout {
        SettingsRow {
            objectName: "row"
            title: "Row"
            description: "What it does"
        }
        ExtensionFrame {
            objectName: "frame"
            extensionId: "test"
            moduleName: "Test"
            modulePageId: ""
            qmlSource: ""
            domain: null
            failed: true
            moduleFailed: false
            disabledAfterCrash: false
            error: "failed"
            settingsApp: null
        }
    }
}
)",
                          QUrl(QStringLiteral("qrc:/test/Fonts.qml")));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto* const window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window);
        QQuickItem* const row = findByObjectName(window->contentItem(), QStringLiteral("row"));
        QVERIFY(row);
        QQuickItem* const description = findByText(row, QStringLiteral("What it does"));
        QQuickItem* const caption = findByObjectName(window->contentItem(), QStringLiteral("module-extension-caption"));
        QVERIFY(description && caption);
        for (const QQuickItem* const text : {description, caption}) {
            const QFont font = text->property("font").value<QFont>();
            QCOMPARE(font.family(), QStringLiteral("Test Family"));
            QCOMPARE(font.pixelSize(), window->property("smallSize").toInt());
        }
    }

    void settingsSliderLoadsWithoutStyleValueVisible()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(
import QtQuick
import org.phosphor.control

SettingsSlider {
    from: 0
    to: 100
    value: 40
    valueSuffix: "%"
}
)",
                          QUrl(QStringLiteral("qrc:/test/SliderDefaultStyle.qml")));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto* const slider = root->property("slider").value<QQuickItem*>();
        QVERIFY(slider);
        QVERIFY(!slider->property("valueVisible").isValid());
    }

    void aCardMakesItsHeaderAccessoryOnlyWhenItHasOne()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(kPage, QUrl(QStringLiteral("qrc:/test/Page.qml")));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto* const page = qobject_cast<QQuickItem*>(root.get());
        QVERIFY(page);

        QQuickItem* const withAccessory = findByObjectName(page, QStringLiteral("accessoryCard"));
        QVERIFY(withAccessory);
        QTRY_VERIFY(findByObjectName(withAccessory, QStringLiteral("accessory")));
        QQuickItem* const loader = findByObjectName(withAccessory, QStringLiteral("headerAccessoryLoader"));
        QVERIFY(loader);
        QVERIFY(loader->property("active").toBool());

        QQuickItem* const without = findByObjectName(page, QStringLiteral("outerCard"));
        QVERIFY(without);
        QQuickItem* const idle = findByObjectName(without, QStringLiteral("headerAccessoryLoader"));
        QVERIFY(idle);
        QVERIFY(!idle->property("active").toBool());
    }

    void aHoldStopsTheHistoryInputsUntilEveryOwnerReleases()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile file(dir.filePath(QStringLiteral("Page.qml")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(
            "import QtQuick\nItem { property QtObject controller: null; property QtObject settingsApp: null }\n");
        file.close();
        const QUrl pageUrl = QUrl::fromLocalFile(file.fileName());

        PhosphorControl::ApplicationController controller;
        for (const char* id : {"a", "b", "c"}) {
            const QString pageId = QString::fromLatin1(id);
            controller.registerPage(new PhosphorControlTest::SimplePage(pageId, &controller), QString(),
                                    pageId.toUpper(), pageUrl);
        }
        controller.setCurrentPageId(QStringLiteral("a"));
        controller.setCurrentPageId(QStringLiteral("b"));
        controller.setCurrentPageId(QStringLiteral("c"));
        QVERIFY(controller.canGoBack());

        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(
            "import QtQuick\nimport org.phosphor.control\n"
            "SettingsAppWindow { width: 900; height: 600\n"
            "    property QtObject first: QtObject {}\n"
            "    property QtObject second: QtObject {} }\n",
            QUrl(QStringLiteral("qrc:/test/Window.qml")));
        std::unique_ptr<QObject> root(component.createWithInitialProperties(
            {{QStringLiteral("controller"), QVariant::fromValue<QObject*>(&controller)}}));
        QVERIFY2(root, qPrintable(component.errorString()));
        auto* const window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        const QPoint center(window->width() / 2, window->height() / 2);
        QObject* const first = window->property("first").value<QObject*>();
        QObject* const second = window->property("second").value<QObject*>();
        QVERIFY(first && second);

        const auto backButton = [&] {
            QTest::mousePress(window, Qt::BackButton, {}, center);
            QTest::mouseRelease(window, Qt::BackButton, {}, center);
        };
        const auto backKey = [&] {
            QTest::keySequence(window, QKeySequence::Back);
        };
        const auto hold = [&](const char* method, QObject* owner) {
            QVERIFY(QMetaObject::invokeMethod(window, method, Q_ARG(QObject*, owner)));
        };

        hold("holdHistoryInput", first);
        hold("holdHistoryInput", second);
        QVERIFY(window->property("historyInputHeld").toBool());
        // One owner releases: the other still holds the inputs.
        hold("releaseHistoryInput", first);
        QVERIFY(window->property("historyInputHeld").toBool());
        backButton();
        backKey();
        QCOMPARE(controller.currentPageId(), QStringLiteral("c"));

        hold("releaseHistoryInput", second);
        QVERIFY(!window->property("historyInputHeld").toBool());
        backButton();
        QTRY_COMPARE(controller.currentPageId(), QStringLiteral("b"));
        backKey();
        QTRY_COMPARE(controller.currentPageId(), QStringLiteral("a"));
    }
};

QTEST_MAIN(TestSettingsKit)
#include "test_settings_kit.moc"
