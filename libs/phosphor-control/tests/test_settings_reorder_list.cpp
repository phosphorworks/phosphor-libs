// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// SettingsReorderList: rows move with the keyboard and with a drag, a moved
// row keeps the focus and its expanded state, a fixed row does not move, and
// the grip is on the other side from right to left.

#include <QAccessible>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTest>

#include <memory>

namespace {

const char* const kPage = R"(
import QtQuick
import QtQuick.Controls.Basic
import org.phosphor.control

Window {
    id: page

    property var order: ["one", "two", "three", "fixed"]
    property bool refuse: false
    property alias list: list

    width: 300
    height: 400
    visible: true

    SettingsReorderList {
        id: list

        width: 300
        headerRowHeight: 40
        items: page.order
        idOf: item => item ?? ""
        reorderableOf: item => item !== "fixed"
        accessibleNameOf: item => "Row " + item
        onMoveRequested: (from, to) => {
            if (page.refuse)
                return;
            const next = page.order.slice();
            next.splice(to, 0, next.splice(from, 1)[0]);
            page.order = next;
        }
        rowDelegate: Component {
            Item {
                id: row

                property bool expandable: true
                property bool expanded: false
                property bool keyboardHosted: false

                function toggle() {
                    expanded = !expanded;
                    parent.setRowExpanded(expanded);
                }

                implicitHeight: expanded ? 90 : 40
                Component.onCompleted: expanded = parent.rowExpanded
            }
        }
    }
}
)";

} // namespace

class TestSettingsReorderList : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init()
    {
        QAccessible::setActive(true);
        QTest::failOnWarning(QRegularExpression(QStringLiteral("(\\.(qml|js)|<Unknown File>):\\d+")));
        QQmlComponent component(&m_engine);
        component.setData(kPage, QUrl(QStringLiteral("qrc:/test/Reorder.qml")));
        m_root.reset(component.create());
        QVERIFY2(m_root, qPrintable(component.errorString()));
        m_window = qobject_cast<QQuickWindow*>(m_root.get());
        QVERIFY(m_window);
        m_list = m_window->property("list").value<QQuickItem*>();
        QVERIFY(m_list);
        m_window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(m_window));
    }

    void cleanup()
    {
        m_root.reset();
    }

    void theKeyboardMovesARowThatKeepsTheFocus()
    {
        row(0)->forceActiveFocus();
        QTest::keyClick(m_window, Qt::Key_Down, Qt::AltModifier);
        QCOMPARE(order(),
                 QStringList(
                     {QStringLiteral("two"), QStringLiteral("one"), QStringLiteral("three"), QStringLiteral("fixed")}));
        QVERIFY(row(1)->hasActiveFocus());
        QTest::keyClick(m_window, Qt::Key_Down, Qt::AltModifier);
        QCOMPARE(order(),
                 QStringList(
                     {QStringLiteral("two"), QStringLiteral("three"), QStringLiteral("one"), QStringLiteral("fixed")}));
        QVERIFY(row(2)->hasActiveFocus());
        QTest::keyClick(m_window, Qt::Key_Up, Qt::AltModifier);
        QCOMPARE(order(),
                 QStringList(
                     {QStringLiteral("two"), QStringLiteral("one"), QStringLiteral("three"), QStringLiteral("fixed")}));

        // A refused move changes nothing, and a later change of the list
        // does not take the focus.
        m_window->setProperty("refuse", true);
        QTest::keyClick(m_window, Qt::Key_Up, Qt::AltModifier);
        QCOMPARE(order(),
                 QStringList(
                     {QStringLiteral("two"), QStringLiteral("one"), QStringLiteral("three"), QStringLiteral("fixed")}));
        QVERIFY(m_list->property("pendingFocusId").toString().isEmpty());
    }

    void aFixedRowDoesNotMove()
    {
        row(3)->forceActiveFocus();
        QTest::keyClick(m_window, Qt::Key_Up, Qt::AltModifier);
        QCOMPARE(order(),
                 QStringList(
                     {QStringLiteral("one"), QStringLiteral("two"), QStringLiteral("three"), QStringLiteral("fixed")}));
        QVERIFY(text(row(3), QAccessible::Description).startsWith(QStringLiteral("This row cannot be reordered.")));
    }

    void eachRowTellsItsPlaceAndItsKeys()
    {
        QCOMPARE(QAccessible::queryAccessibleInterface(m_list)->role(), QAccessible::List);
        QCOMPARE(text(row(1), QAccessible::Name), QStringLiteral("Row two"));
        QCOMPARE(
            text(row(1), QAccessible::Description),
            QStringLiteral("Row 2 of 4. Press Alt+Up or Alt+Down to move this row. Press Enter or Space to show or "
                           "hide its details."));
    }

    void anExpandedRowStaysExpandedAfterAMove()
    {
        row(0)->forceActiveFocus();
        QTest::keyClick(m_window, Qt::Key_Space);
        QTRY_COMPARE(row(0)->height(), 90.0);
        QTRY_COMPARE(m_list->implicitHeight(), 210.0);
        QTest::keyClick(m_window, Qt::Key_Down, Qt::AltModifier);
        QTRY_COMPARE(row(0)->height(), 40.0);
        QTRY_COMPARE(row(1)->height(), 90.0);
        QTRY_COMPARE(m_list->implicitHeight(), 210.0);
    }

    void aDragMovesARow()
    {
        const QPoint start(10, 20);
        QTest::mousePress(m_window, Qt::LeftButton, {}, start);
        for (int y = 30; y <= 105; y += 5) {
            QTest::mouseMove(m_window, QPoint(10, y));
        }
        QTest::mouseRelease(m_window, Qt::LeftButton, {}, QPoint(10, 105));
        QCOMPARE(order(),
                 QStringList(
                     {QStringLiteral("two"), QStringLiteral("three"), QStringLiteral("one"), QStringLiteral("fixed")}));
        QVERIFY(!m_list->property("isDragging").toBool());
        // Each row is in its place again.
        for (int i = 0; i < 4; ++i) {
            QTRY_COMPARE(row(i)->y(), i * 40.0);
        }
    }

    void theGripIsAtTheStartOfTheRow()
    {
        const auto content = [&] {
            QQuickItem* const loader = find(row(0), "QQuickLoader");
            return loader ? loader->mapToItem(m_list, QPointF(0, 0)).x() : -1.0;
        };
        QTRY_VERIFY(content() > 0.0);
        QQmlProperty(m_list, QStringLiteral("LayoutMirroring.enabled"), qmlContext(m_list)).write(true);
        QQmlProperty(m_list, QStringLiteral("LayoutMirroring.childrenInherit"), qmlContext(m_list)).write(true);
        QTRY_COMPARE(content(), 0.0);
    }

private:
    static QQuickItem* find(QQuickItem* item, const char* type)
    {
        const QList<QQuickItem*> children = item->childItems();
        for (QQuickItem* const child : children) {
            if (child->inherits(type)) {
                return child;
            }
            if (QQuickItem* const found = find(child, type)) {
                return found;
            }
        }
        return nullptr;
    }

    /// The row at @p index of the list as it is now.
    QQuickItem* row(int index) const
    {
        const QList<QQuickItem*> children = m_list->childItems();
        for (QQuickItem* const child : children) {
            const QVariant own = child->property("index");
            if (own.isValid() && own.toInt() == index) {
                return child;
            }
        }
        return nullptr;
    }
    QStringList order() const
    {
        const QVariant value = m_window->property("order");
        return (value.metaType() == QMetaType::fromType<QJSValue>() ? value.value<QJSValue>().toVariant() : value)
            .toStringList();
    }
    static QString text(QQuickItem* item, QAccessible::Text kind)
    {
        return QAccessible::queryAccessibleInterface(item)->text(kind);
    }

    QQmlEngine m_engine;
    std::unique_ptr<QObject> m_root;
    QQuickWindow* m_window = nullptr;
    QQuickItem* m_list = nullptr;
};

QTEST_MAIN(TestSettingsReorderList)
#include "test_settings_reorder_list.moc"
