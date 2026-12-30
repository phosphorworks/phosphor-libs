// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// SettingsShortcutField: it records a chord with the keyboard, with and
// without an object that knows the other shortcuts, holds the block of the
// global shortcuts only while it records, and says why it refuses a chord.

#include <QAccessible>
#include <QKeySequence>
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

    property string stored: "Meta+Return"
    property int blocks: 0
    property bool known: false
    property alias field: field
    readonly property bool tipVisible: field !== null && field.ToolTip.toolTip.opened
    readonly property string tipText: field !== null ? field.ToolTip.toolTip.text : ""
    property QtObject others: QtObject {
        function canonical(chord) { return chord === "Meta+X" ? "" : chord; }
        function conflict(chord, selfKey) {
            return chord === "Meta+T" && selfKey !== "terminal" ? { conflict: true, label: "Open a terminal" }
                                                                : { conflict: false };
        }
        function canBlock() { return true; }
        function setBlocked(blocked) { page.blocks += blocked ? 1 : -1; return true; }
    }

    width: 300
    height: 200
    visible: true

    Shortcut {
        sequence: "Ctrl+PgDown"
        onActivated: page.stored = "the window took the chord"
    }

    SettingsShortcutField {
        id: field

        width: 250
        accessibleName: "Launcher"
        clearable: true
        requireModifier: true
        checkConflicts: true
        shortcuts: page.known ? page.others : null
        keySequence: page.stored
        onKeySequenceModified: sequence => page.stored = sequence
    }
}
)";

} // namespace

class TestSettingsShortcutField : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void init()
    {
        QAccessible::setActive(true);
        QTest::failOnWarning(QRegularExpression(QStringLiteral("(\\.(qml|js)|<Unknown File>):\\d+")));
        QQmlComponent component(&m_engine);
        component.setData(kPage, QUrl(QStringLiteral("qrc:/test/Shortcut.qml")));
        m_root.reset(component.create());
        QVERIFY2(m_root, qPrintable(component.errorString()));
        m_window = qobject_cast<QQuickWindow*>(m_root.get());
        QVERIFY(m_window);
        m_field = m_window->property("field").value<QQuickItem*>();
        QVERIFY(m_field);
        m_window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(m_window));
        m_field->forceActiveFocus();
    }

    void cleanup()
    {
        m_root.reset();
    }

    void aFieldWithoutOtherShortcutsRecords_data()
    {
        QTest::addColumn<int>("key");
        QTest::addColumn<int>("modifiers");
        QTest::addColumn<QString>("chord");
        QTest::newRow("order of the modifiers")
            << int(Qt::Key_T) << int(Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier)
            << QStringLiteral("Meta+Alt+Shift+T");
        QTest::newRow("Shift of a symbol")
            << int(Qt::Key_Exclam) << int(Qt::ShiftModifier | Qt::ControlModifier) << QStringLiteral("Ctrl+!");
        QTest::newRow("a shortcut of the window")
            << int(Qt::Key_PageDown) << int(Qt::ControlModifier) << QStringLiteral("Ctrl+PgDown");
        QTest::newRow("Escape with a modifier")
            << int(Qt::Key_Escape) << int(Qt::MetaModifier) << QStringLiteral("Meta+Esc");
    }

    void aFieldWithoutOtherShortcutsRecords()
    {
        QFETCH(int, key);
        QFETCH(int, modifiers);
        QFETCH(QString, chord);
        QTest::keyClick(m_window, Qt::Key_Space);
        QVERIFY(m_field->property("capturing").toBool());
        QTest::keyClick(m_window, Qt::Key(key), Qt::KeyboardModifiers(modifiers));
        QCOMPARE(stored(), chord);
        QVERIFY(!m_field->property("capturing").toBool());
        QCOMPARE(m_field->property("text").toString(), chord);
        // The spelling is that of Qt.
        QCOMPARE(QKeySequence(chord, QKeySequence::PortableText).toString(QKeySequence::PortableText), chord);
    }

    void escapeKeepsTheChordAndDeleteClearsIt()
    {
        QTest::keyClick(m_window, Qt::Key_Return);
        QTest::keyClick(m_window, Qt::Key_Escape);
        QCOMPARE(stored(), QStringLiteral("Meta+Return"));
        QTest::keyClick(m_window, Qt::Key_Delete);
        QCOMPARE(stored(), QString());
        // A reset.
        m_window->setProperty("stored", QStringLiteral("Meta+Return"));
        QCOMPARE(m_field->property("text").toString(), QStringLiteral("Meta+Return"));
    }

    void aRefusedChordSaysWhyAndGoesOnRecording()
    {
        m_window->setProperty("known", true);
        QTest::keyClick(m_window, Qt::Key_Space);
        QTest::keyClick(m_window, Qt::Key_T, Qt::MetaModifier);
        QCOMPARE(description(), QStringLiteral("This shortcut is already assigned to Open a terminal."));
        QTest::keyClick(m_window, Qt::Key_X, Qt::MetaModifier);
        QCOMPARE(description(), QStringLiteral("That key cannot be used in a shortcut."));
        QTest::keyClick(m_window, Qt::Key_Y);
        const QString bare = QStringLiteral("A global shortcut needs a modifier key such as Meta or Ctrl.");
        QCOMPARE(description(), bare);
        QTest::keyClick(m_window, Qt::Key_X, Qt::MetaModifier);
        QCOMPARE_NE(description(), bare);
        // Shift with a letter types a capital letter.
        QTest::keyClick(m_window, Qt::Key_Y, Qt::ShiftModifier);
        QCOMPARE(description(), bare);
        QCOMPARE(stored(), QStringLiteral("Meta+Return"));
        QVERIFY(m_field->property("capturing").toBool());

        m_field->setProperty("conflictKey", QStringLiteral("terminal"));
        QTest::keyClick(m_window, Qt::Key_T, Qt::MetaModifier);
        QCOMPARE(stored(), QStringLiteral("Meta+T"));
    }

    void theTipShowsTheMessage()
    {
        // Nothing can stop the other shortcuts here, so the field says so when it starts to record.
        QTest::keyClick(m_window, Qt::Key_Space);
        QTRY_VERIFY(m_window->property("tipVisible").toBool());
        QCOMPARE(m_window->property("tipText").toString(),
                 QStringLiteral("Shortcuts already in use elsewhere cannot be recorded here."));
        QTest::keyClick(m_window, Qt::Key_Y);
        QCOMPARE(m_window->property("tipText").toString(),
                 QStringLiteral("A global shortcut needs a modifier key such as Meta or Ctrl."));
        QTest::keyClick(m_window, Qt::Key_Escape);
        QTRY_VERIFY(!m_window->property("tipVisible").toBool());
    }

    void theBlockEndsWithEachWayOut_data()
    {
        QTest::addColumn<QString>("way");
        for (const char* const way : {"chord", "escape", "focus", "hidden", "disabled", "destroyed"}) {
            QTest::newRow(way) << QString::fromLatin1(way);
        }
    }

    void theBlockEndsWithEachWayOut()
    {
        QFETCH(QString, way);
        m_window->setProperty("known", true);
        QTest::keyClick(m_window, Qt::Key_Space);
        QCOMPARE(m_window->property("blocks").toInt(), 1);
        if (way == QLatin1String("chord")) {
            QTest::keyClick(m_window, Qt::Key_B, Qt::MetaModifier);
        } else if (way == QLatin1String("escape")) {
            QTest::keyClick(m_window, Qt::Key_Escape);
        } else if (way == QLatin1String("focus")) {
            m_field->setFocus(false);
        } else if (way == QLatin1String("hidden")) {
            m_field->setVisible(false);
        } else if (way == QLatin1String("disabled")) {
            m_field->setEnabled(false);
        } else {
            delete m_field;
        }
        QCOMPARE(m_window->property("blocks").toInt(), 0);
    }

    void theClearButtonIsAtTheEndOfTheText()
    {
        QCOMPARE(QAccessible::queryAccessibleInterface(m_field)->text(QAccessible::Name), QStringLiteral("Launcher"));
        QQuickItem* button = nullptr;
        const QList<QQuickItem*> children = m_field->childItems();
        for (QQuickItem* const child : children) {
            if (child->inherits("QQuickToolButton")) {
                button = child;
            }
        }
        QVERIFY(button);
        QVERIFY(button->isVisible());
        QVERIFY(button->x() > m_field->width() / 2);
        QVERIFY(m_field->property("rightPadding").toReal() >= button->width());
        QQmlProperty(m_field, QStringLiteral("LayoutMirroring.enabled"), qmlContext(m_field)).write(true);
        QQmlProperty(m_field, QStringLiteral("LayoutMirroring.childrenInherit"), qmlContext(m_field)).write(true);
        QTRY_VERIFY(button->x() < m_field->width() / 2);
        QVERIFY(m_field->property("leftPadding").toReal() >= button->width());
        QVERIFY(m_field->property("rightPadding").toReal() < button->width());
        QTest::mouseClick(m_window, Qt::LeftButton, {},
                          button->mapToScene(QPointF(button->width() / 2, button->height() / 2)).toPoint());
        QCOMPARE(stored(), QString());
        QVERIFY(!m_field->property("capturing").toBool());
    }

private:
    QString stored() const
    {
        return m_window->property("stored").toString();
    }
    QString description() const
    {
        return QAccessible::queryAccessibleInterface(m_field)->text(QAccessible::Description);
    }

    QQmlEngine m_engine;
    std::unique_ptr<QObject> m_root;
    QQuickWindow* m_window = nullptr;
    QQuickItem* m_field = nullptr;
};

QTEST_MAIN(TestSettingsShortcutField)
#include "test_settings_shortcut_field.moc"
