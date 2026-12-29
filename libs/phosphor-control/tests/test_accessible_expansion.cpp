// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

/**
 * @file test_accessible_expansion.cpp
 * @brief AccessibleExpansion gives the expandable and expanded states of a row
 *        to the attached Accessible object where Qt has them (Qt 6.12 and
 *        later), and loads with no warning where Qt does not (Qt 6.11).
 *
 * A file that assigns Accessible.expanded directly does not load on Qt 6.11,
 * so the pages set the states through AccessibleExpansion.
 */

#include <PhosphorControl/AccessibleExpansion.h>

#include <QLibraryInfo>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QRegularExpression>
#include <QTest>
#include <QVersionNumber>

#include <memory>

using namespace PhosphorControl;

namespace {

const QByteArray kRow = R"(
import QtQuick
import org.phosphor.control

Item {
    id: row

    property bool canExpand: true
    property bool open: false

    Accessible.role: Accessible.ListItem
    Accessible.name: "Row"

    AccessibleExpansion {
        objectName: "expansion"
        target: row
        expandable: row.canExpand
        expanded: row.open
    }
}
)";

bool qtHasExpandedState()
{
    return QLibraryInfo::version() >= QVersionNumber(6, 12);
}

QVariant accessibleState(QObject* item, const char* name)
{
    return QQmlProperty(item, QStringLiteral("Accessible.") + QLatin1String(name), qmlContext(item)).read();
}

} // namespace

class TestAccessibleExpansion : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init()
    {
        // The row must load with no QML warning on every Qt that the module
        // supports, as the settings pages must. Set for each test, because
        // QTest clears the patterns after each test function.
        QTest::failOnWarning(QRegularExpression(QStringLiteral("\\.qml:\\d+|<Unknown File>")));
    }

    void rowLoadsAndFollowsItsState()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(kRow, QUrl(QStringLiteral("file:///test_accessible_expansion/Row.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> row(component.create());
        QVERIFY(row);
        auto* expansion = row->findChild<AccessibleExpansion*>(QStringLiteral("expansion"));
        QVERIFY(expansion);

        QCOMPARE(expansion->supported(), qtHasExpandedState());
        if (!qtHasExpandedState()) {
            return;
        }
        QCOMPARE(accessibleState(row.get(), "expandable").toBool(), true);
        QCOMPARE(accessibleState(row.get(), "expanded").toBool(), false);

        row->setProperty("open", true);
        QCOMPARE(accessibleState(row.get(), "expanded").toBool(), true);

        // A row that does not expand is never reported as expanded.
        row->setProperty("canExpand", false);
        QCOMPARE(accessibleState(row.get(), "expandable").toBool(), false);
        QCOMPARE(accessibleState(row.get(), "expanded").toBool(), false);
    }

    void clearedTargetWritesNothing()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(kRow, QUrl(QStringLiteral("file:///test_accessible_expansion/Row.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> row(component.create());
        QVERIFY(row);
        auto* expansion = row->findChild<AccessibleExpansion*>(QStringLiteral("expansion"));
        QVERIFY(expansion);

        expansion->setTarget(nullptr);
        QVERIFY(!expansion->supported());
        // No target: a state change writes nothing and does not crash.
        row->setProperty("open", true);
        QCOMPARE(expansion->expanded(), true);
    }
};

QTEST_MAIN(TestAccessibleExpansion)
#include "test_accessible_expansion.moc"
