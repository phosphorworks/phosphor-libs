// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// The controls of the settings page kit that hold text, a path, a time and
// lists: keyboard, accessible name, a reset, a value that the list does not
// have, and right to left. The caller owns the value of each one, so each test
// has a page that stores the value, and one that refuses it.

#include <PhosphorControl/FontFamilies.h>

#include <QAccessible>
#include <QFontDatabase>
#include <QLocale>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQmlListReference>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTest>

#include <functional>
#include <memory>

using PhosphorControl::FontFamilies;

namespace {

QQuickItem* find(QQuickItem* item, const std::function<bool(QQuickItem*)>& match)
{
    if (!item || match(item)) {
        return item;
    }
    const QList<QQuickItem*> children = item->childItems();
    for (QQuickItem* const child : children) {
        if (QQuickItem* const found = find(child, match)) {
            return found;
        }
    }
    return nullptr;
}

QList<QQuickItem*> findAll(QQuickItem* item, const char* type)
{
    QList<QQuickItem*> found;
    if (item->isVisible() && item->inherits(type)) {
        found.append(item);
    }
    const QList<QQuickItem*> children = item->childItems();
    for (QQuickItem* const child : children) {
        found += findAll(child, type);
    }
    return found;
}

QString accessibleText(QObject* object, QAccessible::Text text)
{
    QAccessibleInterface* const iface = QAccessible::queryAccessibleInterface(object);
    return iface ? iface->text(text) : QString();
}

/// A window with one control. The root has the property `stored`, which is
/// what the settings hold, and `control`.
struct Page
{
    explicit Page(const QByteArray& body)
    {
        QQmlComponent component(&engine);
        component.setData(
            "import QtQuick\nimport QtQuick.Controls.Basic\nimport org.phosphor.control\n"
            "Window {\n    id: page\n    width: 500\n    height: 400\n    visible: true\n"
            "    property alias control: loader.item\n    property int writes: 0\n    property bool refuse: false\n"
            "    function store(value) { ++writes; if (!refuse) stored = value; }\n"
                + body + "\n}\n",
            QUrl(QStringLiteral("qrc:/test/Page.qml")));
        root.reset(component.create());
        error = component.errorString();
        window = qobject_cast<QQuickWindow*>(root.get());
        if (window) {
            control = window->property("control").value<QQuickItem*>();
            window->requestActivate();
        }
    }

    bool ready()
    {
        return control && QTest::qWaitForWindowActive(window);
    }
    QVariant stored() const
    {
        const QVariant value = window->property("stored");
        return value.metaType() == QMetaType::fromType<QJSValue>() ? value.value<QJSValue>().toVariant() : value;
    }
    void store(const QVariant& value) const
    {
        window->setProperty("stored", value);
    }
    int writes() const
    {
        return window->property("writes").toInt();
    }
    void type(const QString& text) const
    {
        for (const QChar c : text) {
            QTest::keyClick(window, c.toLatin1());
        }
    }
    void click(QQuickItem* item) const
    {
        QTest::mouseClick(window, Qt::LeftButton, {},
                          item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
    }

    QQmlEngine engine;
    std::unique_ptr<QObject> root;
    QQuickWindow* window = nullptr;
    QQuickItem* control = nullptr;
    QString error;
};

QByteArray loader(const QByteArray& control)
{
    return "    Loader { id: loader; width: 400; focus: true; sourceComponent: Component {\n" + control + "\n    } }";
}

const QByteArray kText = "    property string stored: \"abc\"\n"
    + loader("SettingsTextField { accessibleName: \"Pager\"; focus: true; value: page.stored; "
             "validator: RegularExpressionValidator { regularExpression: /[^!]*/ }\n"
             "onValueModified: v => page.store(v) }");

const QByteArray kPath = "    property string stored: \"\"\n"
    + loader("SettingsPathField { accessibleName: \"Sound\"; value: page.stored\n"
             "onValueModified: v => page.store(v) }");

QByteArray timePage(const QByteArray& locale)
{
    return "    property int stored: 18 * 60\n"
        + loader("SettingsTimeField { accessibleName: \"From\"; focus: true; locale: Qt.locale(\"" + locale
                 + "\"); minutes: page.stored\nonMinutesModified: v => page.store(v) }");
}

const QByteArray kCheck = "    property var stored: [\"gpu\", \"old\"]\n"
    + loader("SettingsCheckList { accessibleName: \"Values\"; maximum: 3; values: page.stored\n"
             "model: [{ text: \"Processor\", value: \"cpu\" }, { text: \"Graphics\", value: \"gpu\" }, "
             "{ text: \"Memory\", value: \"mem\" }]\n"
             "onValuesModified: v => page.store(v) }");

const QByteArray kList = "    property var stored: [\"http\", \"ftp\"]\n"
    + loader("SettingsListEditor { accessibleName: \"Link types\"; nameText: \"Type\"; items: page.stored\n"
             "onItemsModified: v => page.store(v) }");

// The settings hold a map, which gives its names back in their order.
const QByteArray kMap =
    "    property var stored: ({ TERM: \"xterm\", PAGER: \"less\" })\n"
    "    function toItems(map) { return Object.keys(map).sort().map(k => ({ name: k, value: map[k] "
    "})); }\n"
    + loader(
        "SettingsListEditor { twoColumns: true; items: page.toItems(page.stored)\n"
        "onItemsModified: v => { const m = {}; for (const i of v) m[i.name] = i.value; "
        "page.store(m); } }");

} // namespace

class TestSettingsFields : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QAccessible::setActive(true);
    }

    void init()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("(\\.(qml|js)|<Unknown File>):\\d+")));
    }

    // ── SettingsTextField ───────────────────────────────────────────────

    void aTextFieldStagesEachEditAndFollowsAReset()
    {
        Page page(kText);
        QVERIFY2(page.ready(), qPrintable(page.error));
        QCOMPARE(accessibleText(page.control, QAccessible::Name), QStringLiteral("Pager"));
        QVERIFY(page.control->hasActiveFocus());
        QTest::keyClick(page.window, Qt::Key_End);
        page.type(QStringLiteral("de"));
        QCOMPARE(page.stored().toString(), QStringLiteral("abcde"));
        QCOMPARE(page.writes(), 2);

        // A reset while the field still has the focus.
        page.store(QStringLiteral("abc"));
        QCOMPARE(page.control->property("text").toString(), QStringLiteral("abc"));
        page.type(QStringLiteral("f"));
        QCOMPARE(page.stored().toString(), QStringLiteral("abcf"));
    }

    void aTextFieldShowsTheStoredTextAfterARefusedEdit()
    {
        Page page(kText);
        QVERIFY2(page.ready(), qPrintable(page.error));
        page.window->setProperty("refuse", true);
        QTest::keyClick(page.window, Qt::Key_End);
        page.type(QStringLiteral("d"));
        QCOMPARE(page.control->property("text").toString(), QStringLiteral("abcd"));
        page.control->setFocus(false);
        QCOMPARE(page.control->property("text").toString(), QStringLiteral("abc"));
    }

    // ── SettingsPathField ───────────────────────────────────────────────

    void aPathFieldTakesThePathOfTheDialog_data()
    {
        QTest::addColumn<QString>("path");
        QTest::newRow("plain") << QStringLiteral("/tmp/bell.oga");
        QTest::newRow("characters that a URL encodes") << QStringLiteral("/tmp/100% #1? a+b/ü 音.oga");
        QTest::newRow("percent code in the name") << QStringLiteral("/tmp/a%20b.oga");
    }

    void aPathFieldTakesThePathOfTheDialog()
    {
        QFETCH(QString, path);
        Page page(kPath);
        QVERIFY2(page.ready(), qPrintable(page.error));
        QVERIFY(QMetaObject::invokeMethod(page.control, "_take",
                                          Q_ARG(QVariant, QVariant::fromValue(QUrl::fromLocalFile(path)))));
        QCOMPARE(page.stored().toString(), path);
        const QList<QQuickItem*> fields = findAll(page.control, "QQuickTextField");
        QCOMPARE(fields.size(), 1);
        QCOMPARE(fields.first()->property("text").toString(), path);
        // A URL that is no file changes nothing.
        QVERIFY(QMetaObject::invokeMethod(
            page.control, "_take",
            Q_ARG(QVariant, QVariant::fromValue(QUrl(QStringLiteral("https://example.org/a"))))));
        QCOMPARE(page.stored().toString(), path);
    }

    void theBrowseButtonHoldsTheHistoryInputsWhileItsDialogIsOpen()
    {
        Page page(
            "    property list<QtObject> holds\n"
            "    function holdHistoryInput(o) { holds = [o]; }\n"
            "    function releaseHistoryInput(o) { holds = []; }\n"
            + kPath);
        QVERIFY2(page.ready(), qPrintable(page.error));
        page.store(QStringLiteral("/tmp/none/bell.oga"));
        const auto held = [window = page.window] {
            return QQmlListReference(window, "holds").count();
        };
        const QList<QQuickItem*> buttons = findAll(page.control, "QQuickButton");
        QCOMPARE(buttons.size(), 1);
        QCOMPARE(accessibleText(buttons.first(), QAccessible::Name), QStringLiteral("Browse for Sound"));
        buttons.first()->forceActiveFocus();
        QTest::keyClick(page.window, Qt::Key_Space);
        QTRY_COMPARE(held(), 1);
        QObject* const dialog = page.control->findChild<QObject*>(QStringLiteral("settingsPathDialog"));
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_COMPARE(held(), 0);

        // The page goes while its dialog is open.
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_COMPARE(held(), 1);
        QQmlProperty::write(page.control->parentItem(), QStringLiteral("active"), false);
        QTRY_COMPARE(held(), 0);
    }

    // ── SettingsTimeField ───────────────────────────────────────────────

    void aTimeFieldTakesATypedTime_data()
    {
        QTest::addColumn<QByteArray>("locale");
        QTest::addColumn<QString>("typed");
        QTest::addColumn<int>("minutes");
        QTest::newRow("24 hours") << QByteArray("de_DE") << QStringLiteral("07:35") << 7 * 60 + 35;
        QTest::newRow("one digit") << QByteArray("de_DE") << QStringLiteral("7:35") << 7 * 60 + 35;
        QTest::newRow("12 hours") << QByteArray("en_US") << QStringLiteral("7:35 PM") << 19 * 60 + 35;
        QTest::newRow("12 hours, small letters") << QByteArray("en_US") << QStringLiteral("7:35pm") << 19 * 60 + 35;
        QTest::newRow("midnight") << QByteArray("en_US") << QStringLiteral("12:00 AM") << 0;
        QTest::newRow("noon") << QByteArray("en_US") << QStringLiteral("12:00 PM") << 12 * 60;
        QTest::newRow("no such hour") << QByteArray("de_DE") << QStringLiteral("25:00") << 18 * 60;
        QTest::newRow("a part") << QByteArray("de_DE") << QStringLiteral("7:") << 18 * 60;
    }

    void aTimeFieldTakesATypedTime()
    {
        QFETCH(QByteArray, locale);
        QFETCH(QString, typed);
        QFETCH(int, minutes);
        Page page(timePage(locale));
        QVERIFY2(page.ready(), qPrintable(page.error));
        QCOMPARE(accessibleText(page.control, QAccessible::Name), QStringLiteral("From"));
        QTest::keyClick(page.window, Qt::Key_A, Qt::ControlModifier);
        page.type(typed);
        QTest::keyClick(page.window, Qt::Key_Return);
        page.control->setFocus(false);
        QCOMPARE(page.stored().toInt(), minutes);
        // The field shows the time that is stored, in the words of the locale.
        const QString shown =
            QLocale(QString::fromLatin1(locale)).toString(QTime(minutes / 60, minutes % 60), QLocale::ShortFormat);
        QCOMPARE(page.control->property("displayText").toString(), shown);
        QCOMPARE(QQmlProperty::read(page.control, QStringLiteral("contentItem.text")).toString(), shown);
    }

    /// Each time of the day reads back as the same time, in the locales with
    /// other digits, other separators and the half of the day first.
    void aTimeFieldReadsItsOwnText_data()
    {
        QTest::addColumn<QByteArray>("locale");
        for (const char* const name : {"C", "en_US", "de_DE", "ar_EG", "fa_IR", "ko_KR", "zh_TW", "fr_CA", "da_DK",
                                       "bg_BG", "hi_IN", "my_MM", "yo_NG", "dz_BT", "ff_Adlm_GN", "ccp_BD"}) {
            QTest::newRow(name) << QByteArray(name);
        }
    }

    void aTimeFieldReadsItsOwnText()
    {
        QFETCH(QByteArray, locale);
        Page page(timePage(locale));
        QVERIFY2(page.ready(), qPrintable(page.error));
        const QVariant validator = page.control->property("validator");
        const QRegularExpression pattern =
            validator.value<QObject*>()->property("regularExpression").toRegularExpression();
        for (const int minutes : {0, 5, 9 * 60 + 41, 12 * 60, 13 * 60 + 5, 23 * 60 + 59}) {
            page.store(minutes);
            const QString text = page.control->property("displayText").toString();
            QVERIFY2(pattern.match(text).hasMatch(), qPrintable(text));
            QQmlExpression expression(qmlContext(page.control), page.control, QStringLiteral("_parse(displayText)"));
            const QVariant parsed = expression.evaluate();
            QVERIFY2(!expression.hasError(), qPrintable(expression.error().toString()));
            QCOMPARE(parsed.toInt(), minutes);
        }
    }

    /// The desktop style takes each acceptable text while the user types, and
    /// shows it in the format of the locale. A text on the way to another
    /// hour must not be one, or the next digit has no place.
    void aPartOfAnHourIsNotATime()
    {
        Page page(timePage("de_DE"));
        QVERIFY2(page.ready(), qPrintable(page.error));
        const QRegularExpression pattern =
            page.control->property("validator").value<QObject*>()->property("regularExpression").toRegularExpression();
        QVERIFY(!pattern.match(QStringLiteral("0:00")).hasMatch());
        QVERIFY(!pattern.match(QStringLiteral("18:0")).hasMatch());
        QVERIFY(pattern.match(QStringLiteral("07:00")).hasMatch());
    }

    void aStepOfATimeFieldGoesPastMidnight()
    {
        Page page(timePage("de_DE"));
        QVERIFY2(page.ready(), qPrintable(page.error));
        page.store(0);
        QTest::keyClick(page.window, Qt::Key_Down);
        QCOMPARE(page.stored().toInt(), 23 * 60 + 55);
        QTest::keyClick(page.window, Qt::Key_Up);
        QCOMPARE(page.stored().toInt(), 0);
        // The time that the caller refuses is not shown.
        page.window->setProperty("refuse", true);
        QTest::keyClick(page.window, Qt::Key_Up);
        QCOMPARE(page.control->property("displayText").toString(), QStringLiteral("00:00"));
    }

    // ── SettingsCheckList ───────────────────────────────────────────────

    void aCheckListKeepsAValueThatItDoesNotKnow()
    {
        Page page(kCheck);
        QVERIFY2(page.ready(), qPrintable(page.error));
        QCOMPARE(accessibleText(page.control, QAccessible::Name), QStringLiteral("Values"));
        QCOMPARE(accessibleText(page.control, QAccessible::Description), QStringLiteral("2 of 3 selected"));
        const QList<QQuickItem*> boxes = findAll(page.control, "QQuickCheckBox");
        QCOMPARE(boxes.size(), 4);
        QCOMPARE(accessibleText(boxes.at(3), QAccessible::Name), QStringLiteral("old"));
        QVERIFY(boxes.at(3)->property("checked").toBool());

        boxes.at(0)->forceActiveFocus();
        QTest::keyClick(page.window, Qt::Key_Space);
        QCOMPARE(page.stored().toStringList(),
                 QStringList({QStringLiteral("gpu"), QStringLiteral("old"), QStringLiteral("cpu")}));
        // The maximum: the free box takes no more, and the others stay.
        QVERIFY(boxes.at(0)->hasActiveFocus());
        QVERIFY(!boxes.at(2)->isEnabled());
        QVERIFY(boxes.at(1)->isEnabled());

        // The unknown value goes, and its box stays to select it again.
        boxes.at(3)->forceActiveFocus();
        QTest::keyClick(page.window, Qt::Key_Space);
        QCOMPARE(page.stored().toStringList(), QStringList({QStringLiteral("gpu"), QStringLiteral("cpu")}));
        QVERIFY(boxes.at(2)->isEnabled());
        QCOMPARE(findAll(page.control, "QQuickCheckBox"), boxes);
    }

    void aCheckListFollowsAResetAndARefusal()
    {
        Page page(kCheck);
        QVERIFY2(page.ready(), qPrintable(page.error));
        const QList<QQuickItem*> boxes = findAll(page.control, "QQuickCheckBox");
        page.click(boxes.at(0));
        QVERIFY(boxes.at(0)->property("checked").toBool());
        page.store(QStringList{QStringLiteral("gpu")});
        QVERIFY(!boxes.at(0)->property("checked").toBool());
        page.window->setProperty("refuse", true);
        page.click(boxes.at(0));
        QVERIFY(!boxes.at(0)->property("checked").toBool());
        QCOMPARE(page.stored().toStringList(), QStringList{QStringLiteral("gpu")});
    }

    void aCheckListHasOneBoxForEachValue()
    {
        Page page("    property var stored: [\"b\", \"R&D <b>x</b>\", \"R&D <b>x</b>\"]\n    property var known: []\n"
                  + loader("SettingsCheckList { model: page.known; values: page.stored\n"
                           "onValuesModified: v => page.store(v) }"));
        QVERIFY2(page.ready(), qPrintable(page.error));
        // The boxes of an earlier model leave with the event loop.
        QTRY_COMPARE(findAll(page.control, "QQuickCheckBox").size(), 2);
        // The model comes later, with a value that had no entry.
        const auto known = [](const QString& value) {
            return QVariantMap{{QStringLiteral("text"), value.toUpper()}, {QStringLiteral("value"), value}};
        };
        page.window->setProperty("known", QVariantList{known(QStringLiteral("a")), known(QStringLiteral("b"))});
        const auto names = [control = page.control] {
            QStringList list;
            const QList<QQuickItem*> boxes = findAll(control, "QQuickCheckBox");
            for (QQuickItem* const box : boxes) {
                list.append(accessibleText(box, QAccessible::Name));
                if (QQmlProperty::read(box, QStringLiteral("contentItem.text")).toString() != list.last()
                    || QQmlProperty::read(box, QStringLiteral("contentItem.textFormat")).toInt() != Qt::PlainText) {
                    list.append(QStringLiteral("not the plain text"));
                }
            }
            return list;
        };
        const QString raw = QStringLiteral("R&D <b>x</b>");
        QTRY_COMPARE(names(), QStringList({QStringLiteral("A"), QStringLiteral("B"), raw}));
        // The model loses a selected value.
        page.window->setProperty("known", QVariantList{known(QStringLiteral("a"))});
        QTRY_COMPARE(names().size(), 3);
        QVERIFY(names().contains(QStringLiteral("b")));
    }

    // ── SettingsListEditor ──────────────────────────────────────────────

    void aListEditorAddsChangesAndRemovesWithTheKeyboard()
    {
        Page page(kList);
        QVERIFY2(page.ready(), qPrintable(page.error));
        QCOMPARE(accessibleText(page.control, QAccessible::Name), QStringLiteral("Link types"));
        QList<QQuickItem*> fields = findAll(page.control, "QQuickTextField");
        QCOMPARE(fields.size(), 2);
        QCOMPARE(accessibleText(fields.first(), QAccessible::Name), QStringLiteral("Type"));

        QQuickItem* const add = findAll(page.control, "QQuickButton").last();
        add->forceActiveFocus();
        QTest::keyClick(page.window, Qt::Key_Space);
        fields = findAll(page.control, "QQuickTextField");
        QCOMPARE(fields.size(), 3);
        QVERIFY(fields.at(2)->hasActiveFocus());
        // An empty row is not in the settings, and a second one is not made.
        QCOMPARE(page.writes(), 0);
        QTest::keyClick(add->window(), Qt::Key_Tab);
        add->forceActiveFocus();
        QTest::keyClick(page.window, Qt::Key_Space);
        QCOMPARE(findAll(page.control, "QQuickTextField").size(), 3);

        page.type(QStringLiteral("ssh"));
        QCOMPARE(page.stored().toStringList(),
                 QStringList({QStringLiteral("http"), QStringLiteral("ftp"), QStringLiteral("ssh")}));
        QVERIFY(fields.at(2)->hasActiveFocus());

        // Remove the first row: the focus goes to the row in its place.
        QList<QQuickItem*> removes = findAll(page.control, "QQuickToolButton");
        QCOMPARE(accessibleText(removes.first(), QAccessible::Name), QStringLiteral("Remove http"));
        removes.first()->forceActiveFocus();
        QTest::keyClick(page.window, Qt::Key_Space);
        QCOMPARE(page.stored().toStringList(), QStringList({QStringLiteral("ftp"), QStringLiteral("ssh")}));
        QVERIFY(removes.at(1)->hasActiveFocus());
        QTest::keyClick(page.window, Qt::Key_Space);
        QTest::keyClick(page.window, Qt::Key_Space);
        QVERIFY(page.stored().toStringList().isEmpty());
        QVERIFY(add->hasActiveFocus());
    }

    void aListEditorSaysWhyARowIsNotSaved()
    {
        Page page(kList);
        QVERIFY2(page.ready(), qPrintable(page.error));
        const QList<QQuickItem*> fields = findAll(page.control, "QQuickTextField");
        fields.at(1)->forceActiveFocus();
        QTest::keyClick(page.window, Qt::Key_A, Qt::ControlModifier);
        page.type(QStringLiteral("http"));
        QCOMPARE(page.stored().toStringList(), QStringList{QStringLiteral("http")});
        const QString reason = QStringLiteral("This row is not saved, because “http” is in the list already.");
        QCOMPARE(accessibleText(fields.at(1), QAccessible::Description), reason);
        QVERIFY(find(page.control, [&](QQuickItem* item) {
            return item->isVisible() && item->property("text").toString() == reason;
        }));
        // On the way to another name, the row and its focus stay.
        page.type(QStringLiteral("s"));
        QCOMPARE(page.stored().toStringList(), QStringList({QStringLiteral("http"), QStringLiteral("https")}));
        QVERIFY(fields.at(1)->hasActiveFocus());
        QVERIFY(accessibleText(fields.at(1), QAccessible::Description).isEmpty());
    }

    void aListEditorShowsAnotherOrderWhileItHasTheFocus()
    {
        Page page(kList);
        QVERIFY2(page.ready(), qPrintable(page.error));
        findAll(page.control, "QQuickTextField").first()->forceActiveFocus();
        page.store(QStringList{QStringLiteral("ftp"), QStringLiteral("http")});
        QList<QQuickItem*> fields = findAll(page.control, "QQuickTextField");
        QCOMPARE(fields.first()->property("text").toString(), QStringLiteral("ftp"));
        // The next edit keeps the order.
        fields.last()->forceActiveFocus();
        QTest::keyClick(page.window, Qt::Key_End);
        page.type(QStringLiteral("s"));
        QCOMPARE(page.stored().toStringList(), QStringList({QStringLiteral("ftp"), QStringLiteral("https")}));
    }

    void aListEditorSaysThatAnEmptiedRowIsNotSaved()
    {
        Page page(kList);
        QVERIFY2(page.ready(), qPrintable(page.error));
        const QList<QQuickItem*> fields = findAll(page.control, "QQuickTextField");
        fields.at(1)->forceActiveFocus();
        QTest::keyClick(page.window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(page.window, Qt::Key_Delete);
        QCOMPARE(page.stored().toStringList(), QStringList{QStringLiteral("http")});
        QCOMPARE(accessibleText(fields.at(1), QAccessible::Description),
                 QStringLiteral("This row is not saved, because it is empty."));
    }

    void aListEditorRemovesADuplicateOfTheFile()
    {
        Page page(kList);
        QVERIFY2(page.ready(), qPrintable(page.error));
        page.store(QStringList{QStringLiteral("a"), QStringLiteral("a"), QString(), QStringLiteral("b")});
        QCOMPARE(findAll(page.control, "QQuickTextField").size(), 4);
        // The focus alone changes nothing.
        findAll(page.control, "QQuickTextField").first()->forceActiveFocus();
        page.window->contentItem()->forceActiveFocus();
        QCOMPARE(page.writes(), 0);
        page.click(findAll(page.control, "QQuickToolButton").at(1));
        QCOMPARE(page.stored().toStringList(), QStringList({QStringLiteral("a"), QStringLiteral("b")}));
        page.window->contentItem()->forceActiveFocus();
        QVERIFY(findAll(page.control, "QQuickTextField").size() < 4);
    }

    void aListEditorGivesTheOtherRowOfARemovedName()
    {
        Page page(kMap);
        QVERIFY2(page.ready(), qPrintable(page.error));
        const QList<QQuickItem*> fields = findAll(page.control, "QQuickTextField");
        const QString first = fields.at(0)->property("text").toString();
        const QString other = fields.at(3)->property("text").toString();
        fields.at(2)->forceActiveFocus();
        QTest::keyClick(page.window, Qt::Key_A, Qt::ControlModifier);
        page.type(first);
        QCOMPARE(page.stored().toMap().size(), 1);
        page.click(findAll(page.control, "QQuickToolButton").first());
        QCOMPARE(page.stored().toMap(), QVariantMap({{first, other}}));
    }

    void aListEditorKeepsItsRowsWhileACallerSortsThem()
    {
        Page page(kMap);
        QVERIFY2(page.ready(), qPrintable(page.error));
        QList<QQuickItem*> fields = findAll(page.control, "QQuickTextField");
        QCOMPARE(fields.size(), 4);
        QCOMPARE(fields.at(0)->property("text").toString(), QStringLiteral("PAGER"));
        // The value of a row: "Value of PAGER".
        QCOMPARE(accessibleText(fields.at(1), QAccessible::Name), QStringLiteral("Value of PAGER"));

        // A name that sorts after the other one.
        fields.at(0)->forceActiveFocus();
        QTest::keyClick(page.window, Qt::Key_A, Qt::ControlModifier);
        page.type(QStringLiteral("ZED"));
        QVERIFY(fields.at(0)->hasActiveFocus());
        QCOMPARE(fields.at(0)->property("text").toString(), QStringLiteral("ZED"));
        QCOMPARE(page.stored().toMap(),
                 QVariantMap({{QStringLiteral("TERM"), QStringLiteral("xterm")},
                              {QStringLiteral("ZED"), QStringLiteral("less")}}));
        // A menu or another window takes the focus: the rows stay.
        page.window->contentItem()->forceActiveFocus();
        QCOMPARE(findAll(page.control, "QQuickTextField"), fields);
        QCOMPARE(fields.at(0)->property("text").toString(), QStringLiteral("ZED"));
        // A change of the settings from outside gives their order.
        page.store(QVariantMap(
            {{QStringLiteral("TERM"), QStringLiteral("vt100")}, {QStringLiteral("ZED"), QStringLiteral("less")}}));
        fields = findAll(page.control, "QQuickTextField");
        QCOMPARE(fields.at(0)->property("text").toString(), QStringLiteral("TERM"));
    }

    void aListEditorFollowsAResetAndKeepsTheOtherFields()
    {
        Page page("    property var stored: [{ app: \"one\", time: 5, icon: { name: \"i\" } }]\n"
                  + loader("SettingsListEditor { twoColumns: true; nameRole: \"app\"; valueRole: \"time\"\n"
                           "newValue: -1; items: page.stored\n"
                           "valueDelegate: Component { SpinBox { from: -1; to: 9; "
                           "Accessible.name: parent.accessibleValueName; value: parent.rowItem.time ?? -1; "
                           "onValueModified: parent.setRowValue(value) } }\n"
                           "onItemsModified: v => page.store(v) }"));
        QVERIFY2(page.ready(), qPrintable(page.error));
        const QList<QQuickItem*> spins = findAll(page.control, "QQuickSpinBox");
        QCOMPARE(spins.size(), 1);
        spins.first()->forceActiveFocus();
        QTest::keyClick(page.window, Qt::Key_Up);
        QVariantMap row = page.stored().toList().value(0).toMap();
        QCOMPARE(row.value(QStringLiteral("time")).toInt(), 6);
        QCOMPARE(row.value(QStringLiteral("icon")).toMap().value(QStringLiteral("name")).toString(),
                 QStringLiteral("i"));
        page.store(QVariantList());
        QTRY_VERIFY(findAll(page.control, "QQuickSpinBox").isEmpty());
        QCOMPARE(page.writes(), 1);
    }

    void theRowsMirrorFromRightToLeft()
    {
        for (const QByteArray& body : {kList, kPath, kCheck}) {
            Page page(body);
            QVERIFY2(page.ready(), qPrintable(page.error));
            const char* const type = body == kCheck ? "QQuickCheckBox" : "QQuickTextField";
            QQuickItem* const item = findAll(page.control, type).first();
            QQuickItem* const part = body == kCheck
                ? item->property("indicator").value<QQuickItem*>()
                : findAll(page.control, body == kPath ? "QQuickButton" : "QQuickToolButton").first();
            const qreal other = page.control->width() / 2;
            const auto x = [part, control = page.control] {
                return part->mapToItem(control, QPointF(part->width() / 2, 0)).x();
            };
            const bool right = x() > other;
            QQmlProperty(page.window->contentItem(), QStringLiteral("LayoutMirroring.enabled"), qmlContext(page.window))
                .write(true);
            QQmlProperty(page.window->contentItem(), QStringLiteral("LayoutMirroring.childrenInherit"),
                         qmlContext(page.window))
                .write(true);
            QTRY_COMPARE(x() > other, !right);
        }
    }

    // ── FontFamilies ────────────────────────────────────────────────────

    // A sandbox can have no font at all, so the lists compare with what Qt
    // finds.
    void fontFamiliesHasTheInstalledFonts()
    {
        QStringList all;
        QStringList fixed;
        const QStringList names = QFontDatabase::families();
        for (const QString& name : names) {
            if (QFontDatabase::isPrivateFamily(name)) {
                continue;
            }
            all.append(name);
            if (QFontDatabase::isFixedPitch(name)) {
                fixed.append(name);
            }
        }
        const auto values = [](const FontFamilies& fonts) {
            QStringList list;
            const QVariantList options = fonts.options();
            for (const QVariant& option : options) {
                list.append(option.toMap().value(QStringLiteral("value")).toString());
            }
            return list;
        };
        FontFamilies fonts;
        QSignalSpy changed(&fonts, &FontFamilies::optionsChanged);
        QCOMPARE(values(fonts), all);
        fonts.setFixedWidthOnly(true);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(values(fonts), fixed);
        fonts.setDefaultText(QStringLiteral("Same as desktop"));
        QCOMPARE(values(fonts), QStringList(QString()) + fixed);
        QCOMPARE(fonts.options().first().toMap().value(QStringLiteral("text")).toString(),
                 QStringLiteral("Same as desktop"));
        fonts.setDefaultText(QStringLiteral("Same as desktop"));
        QCOMPARE(changed.count(), 2);
    }

    void aFontThatIsNotInstalledStaysInItsList()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(
import QtQuick
import org.phosphor.control
Item {
    property string stored: "No Such Font"
    property alias options: fonts.options
    FontFamilies { id: fonts; defaultText: "Default"; storedValue: stored }
}
)",
                          QUrl(QStringLiteral("qrc:/test/Fonts.qml")));
        const std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        const auto second = [&] {
            return root->property("options").toList().value(1).toMap();
        };
        QCOMPARE(second().value(QStringLiteral("value")).toString(), QStringLiteral("No Such Font"));
        QCOMPARE(second().value(QStringLiteral("text")).toString(), QStringLiteral("No Such Font (not installed)"));
        const qsizetype count = root->property("options").toList().size();
        root->setProperty("stored", QString());
        QCOMPARE(root->property("options").toList().size(), count - 1);
    }
};

QTEST_MAIN(TestSettingsFields)
#include "test_settings_fields.moc"
