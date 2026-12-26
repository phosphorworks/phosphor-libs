// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorFsLoader/SettingsFile.h>
#include <PhosphorFsLoader/SettingsFileWatcher.h>

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>
#include <optional>

#include <unistd.h>

using namespace PhosphorFsLoader;

// Named: a lambda of the test class holds a Watched, and a type without linkage warns there.
namespace SettingsFileTest {

constexpr int kDebounceMs = 20;
constexpr int kMistakeDelayMs = 100;
/// Longer than the debounce and the mistake delay together.
constexpr int kQuietMs = 300;
/// A delay that does not end while a test writes again. waitForALateMistake() makes it short after that.
constexpr int kLongDelayMs = 5000;

const QByteArray kGood = QByteArrayLiteral("{\"gap\": 8}");
const QByteArray kFaulty = QByteArrayLiteral("{\"gap\": }");

[[nodiscard]] bool writeInPlace(const QString& path, const QByteArray& content)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(content) == content.size();
}

[[nodiscard]] bool replaceByRename(const QString& path, const QByteArray& content)
{
    QSaveFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(content) == content.size() && f.commit();
}

/// A watcher on a file in a directory of its own, and a spy on each signal.
struct Watched
{
    explicit Watched(const QByteArray& content = kGood)
        : path(dir.filePath(QStringLiteral("appearance.json")))
        , isReady(dir.isValid() && writeInPlace(path, content))
        , watcher(std::make_unique<SettingsFileWatcher>(path))
        , good(watcher.get(), &SettingsFileWatcher::settingsRead)
        , mistakes(watcher.get(), &SettingsFileWatcher::mistakeFound)
        , removed(watcher.get(), &SettingsFileWatcher::fileRemoved)
    {
        watcher->setDebounceInterval(kDebounceMs);
        watcher->setMistakeDelay(kMistakeDelayMs);
    }

    /// Waits until a delay that still runs would have told its mistake.
    void waitForALateMistake()
    {
        // This starts a running delay again with the new time, and starts no other one.
        watcher->setMistakeDelay(kMistakeDelayMs);
        QTest::qWait(kQuietMs);
    }

    QTemporaryDir dir;
    QString path;
    bool isReady;
    std::unique_ptr<SettingsFileWatcher> watcher;
    QSignalSpy good;
    QSignalSpy mistakes;
    QSignalSpy removed;
};

} // namespace SettingsFileTest

using namespace SettingsFileTest;

class TestSettingsFile : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void aGoodTextGivesItsObject()
    {
        const auto settings = parseSettings(kGood);
        QVERIFY(settings.has_value());
        QCOMPARE(settings->value(QLatin1String("gap")).toInt(), 8);
        QVERIFY(parseSettings("{}").has_value());
    }

    void theReasonOfAMistake_data()
    {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<int>("line");
        QTest::addColumn<QString>("reason");
        const auto row = [](const char* name, const char* text, int line, const char* reason) {
            QTest::newRow(name) << QByteArray(text) << line << QString::fromLatin1(reason);
        };
        row("empty", "", 0, "the file is empty");
        row("only spaces", " \n\n", 0, "the file is empty");
        row("comma after a number", "{\n\"a\": 1\n\"b\": 2\n}", 2, "a comma is missing");
        row("comma after a text", "{\n\"a\": \"x\"\n\n\"b\": 2\n}", 2, "a comma is missing");
        row("comma after a word", "{\"a\": true\n\"b\": 2}", 1, "a comma is missing");
        row("comma after an object", "{\"a\": {\n}\n\"b\": 2}", 2, "a comma is missing");
        row("comma in a list", "{\"a\": [1\n2]}", 1, "a comma is missing");
        row("comma before }", "{\"a\": 1,\n}", 1, "there is an extra comma");
        row("comma before ]", "{\"a\": [1,\n]}", 1, "there is an extra comma");
        row("two commas", "{\"a\": 1,\n,\"b\": 2}", 2, "there is an extra comma");
        row("two commas in a list", "{\"a\": [1,\n,2]}", 2, "there is an extra comma");
        row("first a comma", "{\n,\"a\": 1}", 2, "there is an extra comma");
        row("colon", "{\n\"a\" 1}", 2, "a colon is missing");
        row("colon at the end", "{\n\"a\"\n", 2, "a colon is missing");
        row("value", "{\n\"a\": }", 2, "a value is missing");
        row("value before a comma", "{\n\"a\": ,\"b\": 1}", 2, "a value is missing");
        row("value at the end", "{\n\"a\":\n\n", 2, "a value is missing");
        row("half object", "{\n\"a\": 1\n\n", 2, "a closing } is missing");
        row("only the start", "{", 1, "a closing } is missing");
        row("half list", "{\"a\": [1, 2\n", 1, "a closing ] is missing");
        row("list closed with }", "{\"a\": [1, 2}", 1, "a closing ] is missing");
        row("empty list closed with }", "{\"a\": [}", 1, "a closing ] is missing");
        row("object closed with ]", "{\"a\": 1]", 1, "a closing } is missing");
        row("word", "{\n\"a\": tru}", 2, "a value is not valid");
        row("capital letter", "{\"a\": True}", 1, "a value is not valid");
        row("number with a zero", "{\"a\": 01}", 1, "a value is not valid");
        row("negative number with a zero", "{\"a\": -01}", 1, "a value is not valid");
        row("number with a plus", "{\"a\": +1}", 1, "a value is not valid");
        row("nan", "{\"a\": nan}", 1, "a value is not valid");
        row("infinity", "{\"a\": -inf}", 1, "a value is not valid");
        row("only a minus", "{\"a\": -}", 1, "a value is not valid");
        row("numbers that Qt takes", "{\"a\": .5, \"b\": 5., \"c\": -.5, \"d\": 0.5\n\"e\": 0}", 1,
            "a comma is missing");
        row("color", "{\n\"a\": #3daee9}", 2, "a text must be in double quotation marks");
        row("color in a list", "{\"a\": [\"x\", #fff]}", 1, "a text must be in double quotation marks");
        row("comment before a value", "{\"a\": # c\n1}", 1, "a comment is not allowed");
        row("mistake after a text with a line break", "{\"a\": \"x\ny\",\n\"b\": 1\n\"c\": 2}", 3,
            "a comma is missing");
        row("open name", "{\"a: 1,\n\"b\": 2}", 1, "a closing quotation mark is missing");
        row("name without marks", "{\na: 1}", 2, "a name must be in double quotation marks");
        row("name in single marks", "{'a': 1}", 1, "a name must be in double quotation marks");
        row("no name", "{: 1}", 1, "a name is missing");
        row("text in single marks", "{\"a\": 'x'}", 1, "a text must be in double quotation marks");
        row("open text", "{\n\"a\": \"x\n\"b\": 2}", 2, "a closing quotation mark is missing");
        row("open text at the end", "{\"a\": \"x}", 1, "a closing quotation mark is missing");
        row("open text after an escape", "{\"a\": \"x\\\"}", 1, "a closing quotation mark is missing");
        row("escape at the end", "{\"a\": \"x\\", 1, "a closing quotation mark is missing");
        row("escape", "{\"a\": \"\\u12\"}", 1, "\\u needs four digits from 0 to F");
        row("two ends", "{\"a\": 1}\n}", 2, "there is an extra }");
        row("text after the end", "{\"a\": 1}\nx", 2, "there is text after the last }");
        row("line comment", "{\n// c\n\"a\": 1}", 2, "a comment is not allowed");
        row("comment directly after a number", "{\"a\": 8//c\n}", 1, "a comment is not allowed");
        row("comment directly after a word", "{\"a\": true#c\n}", 1, "a comment is not allowed");
        row("block comment directly after a number", "{\"a\": 8/*c*/}", 1, "a comment is not allowed");
        row("ratio", "{\"a\": 16/9}", 1, "a value is not valid");
        row("time", "{\"a\": 12:30}", 1, "a value is not valid");
        row("slash as a value", "{\"a\": /home}", 1, "a value is not valid");
        row("block comment", "{\"a\": /* c */ 1}", 1, "a comment is not allowed");
        row("comment at the start", "# c\n{}", 1, "a comment is not allowed");
        row("list", "[1]", 1, "the settings must be between { and }");
        row("text", "\nx", 2, "the settings must be between { and }");
        row("only a byte order mark", "\xef\xbb\xbf\n", 0, "the file is empty");
        row("name without its closing mark", "{\"font: \"Noto\", \"size\": 8}", 1,
            "a closing quotation mark is missing");
        row("text without its closing mark", "{\n\"a\": \"x, \"b\": 1}", 2, "a closing quotation mark is missing");
        row("comma after a text that ends in a comma", "{\"a\": \"x,\"\n\"b\": 1}", 1, "a comma is missing");
        row("extra ] in the file", "{\"a\": [1, 2]],\n\"b\": 1}", 1, "there is an extra ]");
        row("extra } in the file", "{\"a\": {\"x\": 1}},\n\"b\": 2\n}", 1, "there is an extra }");
        row("list of objects without its end", "{\"a\": [{\"x\": 1}, {\"y\": 2}}", 1, "a closing ] is missing");
        row("extra ] before the end of an object", "{\"a\": {\"b\": [1]]}}", 1, "there is an extra ]");
        row("extra ] in an empty object", "{\"a\": {]}}", 1, "there is an extra ]");
        row("extra } in an empty list", "{\"a\": [}]}", 1, "there is an extra }");
        row("two ends in the wrong order", "{\"a\": [1}]", 1, "a closing ] is missing");
        row("brackets in a text", "{\"a\": [\"]]\\\"]\", 1}", 1, "a closing ] is missing");
        row("object in a list without its end", "{\"a\": [{\"b\": [1]]}", 1, "a closing } is missing");
        row("name of an object without its closing mark", "{\"gaps: {\"inner\": 8}}", 1,
            "a closing quotation mark is missing");
        row("extra } before the end of a list", "{\"a\": [{\"x\": 1}}]}", 1, "there is an extra }");
        row("name before a color without its closing mark", "{\"accent: \"#3daee9\"}", 1,
            "a closing quotation mark is missing");
        row("color in a list without its closing mark", "{\"a\": [\"#fff, \"#000\"]}", 1,
            "a closing quotation mark is missing");
        row("comment after a text that ends in a comma", "{\"a\": \"x,\"# note\n}", 1, "a comment is not allowed");
        row("color before a text", "{\"a\": #3daee9 \"b\": 1}", 1, "a text must be in double quotation marks");
        row("color before a comment", "{\"a\": #3daee9 // accent\n}", 1, "a text must be in double quotation marks");
        row("name of a list without its closing mark", "{\"list: [\"a\"]}", 1, "a closing quotation mark is missing");
        row("comma after the end", "{\"a\": 1},\n", 1, "there is an extra comma");
        row("comment that starts as a color", "{\"a\": [\n#disabled\n\"x\"]}", 2, "a comment is not allowed");
        row("comment that starts with a short color", "{\"a\": [\n#add more here\n\"x\"]}", 2,
            "a comment is not allowed");
        row("color with a digit too few", "{\"a\": #3dae9 }", 1, "a text must be in double quotation marks");
        row("color with its transparency", "{\"a\": #ff3daee9}", 1, "a text must be in double quotation marks");
        row("no-break space before a name", "{\n\xc2\xa0\"a\": 1}", 2,
            "a no-break space is not allowed, use a normal space");
        row("no-break space after a number", "{\"a\": 1\xc2\xa0}", 1,
            "a no-break space is not allowed, use a normal space");
        row("not UTF-8 before a missing comma", "{\"a\": \"\xe9\",\n\"b\": 1\n\"c\": 2}", 1,
            "a character is not valid UTF-8");
        row("not UTF-8 on the line of a missing comma", "{\"a\": \"\xe9\" \"c\": 2}", 1,
            "a character is not valid UTF-8");
        row("not UTF-8 after a missing comma", "{\"a\": 1 \"b\": \"\xe9\"}", 1, "a comma is missing");
        row("not UTF-8", "{\n\"a\": \"\xff\"}", 2, "a character is not valid UTF-8");
        row("after a byte order mark", "\xef\xbb\xbf{\n\"a\": }", 2, "a value is missing");
    }

    void theReasonOfAMistake()
    {
        QFETCH(QByteArray, text);
        QFETCH(int, line);
        QFETCH(QString, reason);
        const auto settings = parseSettings(text);
        QVERIFY(!settings.has_value());
        QCOMPARE(settings.error().reason, reason);
        QCOMPARE(settings.error().line, line);
    }

    // A wrong reason tells the user to remove a bracket that is needed, or to add one that is too many.
    void eachBracketThatIsMissingOrTooMany()
    {
        const QByteArray text = QByteArrayLiteral("{\"a\": [{\"b\": [[{\"c\": {\"d\": [2, \"]}\"]}}]]}]}");
        QVERIFY(parseSettings(text).has_value());
        const qsizetype inText = text.indexOf("]}\"");
        for (qsizetype at = 0; at < text.size(); ++at) {
            const char c = text.at(at);
            if ((c != '}' && c != ']') || at == inText || at == inText + 1) {
                continue;
            }
            QByteArray without = text;
            without.remove(at, 1);
            const auto missing = parseSettings(without);
            QVERIFY2(!missing.has_value(), without.constData());
            QVERIFY2(missing.error().reason == QStringLiteral("a closing %1 is missing").arg(QLatin1Char(c)),
                     qPrintable(QString::fromUtf8(without) + missing.error().reason));
            QByteArray twice = text;
            twice.insert(at, c);
            const auto extra = parseSettings(twice);
            QVERIFY2(!extra.has_value(), twice.constData());
            QVERIFY2(extra.error().reason == QStringLiteral("there is an extra %1").arg(QLatin1Char(c)),
                     qPrintable(QString::fromUtf8(twice) + extra.error().reason));
        }
    }

    void manyBracketsGiveAReason()
    {
        const auto settings = parseSettings("{\"a\": " + QByteArray(5000, '[') + QByteArray(5000, ']') + "}");
        QVERIFY(!settings.has_value());
        QCOMPARE(settings.error().reason, QStringLiteral("there are too many levels of brackets"));
        QVERIFY(!parseSettings("{\"a\": " + QByteArray(1000000, '[')).has_value());
    }

    // The scan must not read past the end of any half-written text, and must find a reason for each one.
    void eachHalfOfATextHasAReason()
    {
        const QByteArray text = QByteArrayLiteral(
            "{\"a\": [1, -2.5e3, {\"b\": \"x\\u00e9\\\"\"}], \"c\": {\"d\": null, \"e\": [true, false]}}");
        QVERIFY(parseSettings(text).has_value());
        for (qsizetype size = 1; size < text.size(); ++size) {
            const auto settings = parseSettings(text.left(size));
            QVERIFY2(!settings.has_value(), text.left(size).constData());
            QCOMPARE(settings.error().line, 1);
            QVERIFY2(settings.error().reason != QLatin1String("the text is not valid JSON"),
                     text.left(size).constData());
        }
    }

    void aPathThatIsNoSettingsFile()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto missing = readSettingsFile(dir.filePath(QStringLiteral("none.json")));
        QVERIFY(!missing.has_value());
        QCOMPARE(missing.error(), (SettingsFileMistake{0, QStringLiteral("the file does not exist")}));
        const auto folder = readSettingsFile(dir.path());
        QVERIFY(!folder.has_value());
        QCOMPARE(folder.error(), (SettingsFileMistake{0, QStringLiteral("it is not a file")}));
    }

    void theTextOfTheMessages()
    {
        const QString path = QStringLiteral("/home/user/.config/x/appearance.json");
        QCOMPARE(settingsFileMessageTitle(), QStringLiteral("Mistake in a settings file"));

        const SettingsFileMistake comma{12, QStringLiteral("a comma is missing")};
        QCOMPARE(settingsFileMessage(path, comma, SettingsFallback::Current),
                 QStringLiteral("appearance.json, line 12: a comma is missing. Keeping the current settings."));
        QCOMPARE(settingsFileMessage(path, comma, SettingsFallback::Defaults),
                 QStringLiteral("appearance.json, line 12: a comma is missing. Using the defaults."));
        const SettingsFileMistake empty{0, QStringLiteral("the file is empty")};
        QCOMPARE(settingsFileMessage(path, empty, SettingsFallback::Current),
                 QStringLiteral("appearance.json: the file is empty. Keeping the current settings."));

        const QString gap = QStringLiteral("gap must be a whole number from 0 to 200");
        QCOMPARE(
            settingsFileMessage(path, QStringList{gap}, SettingsFallback::Current),
            QStringLiteral("appearance.json: gap must be a whole number from 0 to 200. Keeping the current value."));
        QCOMPARE(settingsFileMessage(path, QStringList{gap}, SettingsFallback::Defaults),
                 QStringLiteral("appearance.json: gap must be a whole number from 0 to 200. Using the default."));
        const QStringList several{gap, QStringLiteral("b"), QStringLiteral("c")};
        QCOMPARE(settingsFileMessage(path, several, SettingsFallback::Current),
                 QStringLiteral("appearance.json: gap must be a whole number from 0 to 200. 2 more mistakes. Keeping "
                                "the current values."));
        QCOMPARE(settingsFileMessage(path, several, SettingsFallback::Defaults),
                 QStringLiteral("appearance.json: gap must be a whole number from 0 to 200. 2 more mistakes. Using the "
                                "defaults."));
        QCOMPARE(settingsFileMessage(path, QStringList{gap}, SettingsFallback::LeftOut),
                 QStringLiteral("appearance.json: gap must be a whole number from 0 to 200. Leaving it out."));
        QCOMPARE(settingsFileMessage(path, several, SettingsFallback::LeftOut),
                 QStringLiteral("appearance.json: gap must be a whole number from 0 to 200. 2 more mistakes. Leaving "
                                "them out."));
        // The number is not a part of a list in the reason. The singular is right without a translation too.
        const QStringList two{QStringLiteral("edge must be one of: top, bottom"), gap};
        QCOMPARE(settingsFileMessage(path, two, SettingsFallback::Current),
                 QStringLiteral("appearance.json: edge must be one of: top, bottom. 1 more mistake. Keeping the "
                                "current values."));
        QVERIFY(settingsFileMessage(path, QStringList(), SettingsFallback::Current).isEmpty());
        // A marker in a reason stays as it is.
        QCOMPARE(settingsFileMessage(path, QStringList{QStringLiteral("format must hold %1 or %2")},
                                     SettingsFallback::Current),
                 QStringLiteral("appearance.json: format must hold %1 or %2. Keeping the current value."));
    }

    void aGoodSaveComesAtOnce()
    {
        Watched w;
        QVERIFY(w.isReady);
        // The test fails when a good file waits for the mistake delay.
        w.watcher->setMistakeDelay(60000);
        QVERIFY(replaceByRename(w.path, "{\"gap\": 12}"));
        QTRY_COMPARE(w.good.count(), 1);
        QCOMPARE(w.good.at(0).at(0).toJsonObject().value(QLatin1String("gap")).toInt(), 12);
        QCOMPARE(w.mistakes.count(), 0);
    }

    void eachFaultySaveGivesOneMistake()
    {
        Watched w;
        QVERIFY(w.isReady);
        QVERIFY(replaceByRename(w.path, kFaulty));
        QTRY_COMPARE(w.mistakes.count(), 1);
        const auto mistake = w.mistakes.at(0).at(0).value<SettingsFileMistake>();
        QCOMPARE(mistake, (SettingsFileMistake{1, QStringLiteral("a value is missing")}));
        QTest::qWait(kQuietMs);
        QCOMPARE(w.mistakes.count(), 1);
        // The same mistake in a second save.
        QVERIFY(replaceByRename(w.path, kFaulty));
        QTRY_COMPARE(w.mistakes.count(), 2);
        QVERIFY(replaceByRename(w.path, kGood));
        QTRY_COMPARE(w.good.count(), 1);
        QTest::qWait(kQuietMs);
        QCOMPARE(w.mistakes.count(), 2);
    }

    void aSaveInTwoStepsGivesNoMistake_data()
    {
        QTest::addColumn<QByteArray>("half");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("half") << QByteArrayLiteral("{\"gap\":");
    }

    void aSaveInTwoStepsGivesNoMistake()
    {
        QFETCH(QByteArray, half);
        Watched w;
        QVERIFY(w.isReady);
        w.watcher->setMistakeDelay(kLongDelayMs);
        QVERIFY(writeInPlace(w.path, half));
        // Longer than the debounce, so that the watcher reads the half file.
        QTest::qWait(kDebounceMs * 5);
        QVERIFY(writeInPlace(w.path, "{\"gap\": 14}"));
        QTRY_COMPARE(w.good.count(), 1);
        w.waitForALateMistake();
        QCOMPARE(w.good.count(), 1);
        QCOMPARE(w.mistakes.count(), 0);
    }

    // The save comes when the delay of the mistake before is almost over, and the debounce of the watch did not end.
    void aSaveJustBeforeTheEndOfTheDelay_data()
    {
        QTest::addColumn<QByteArray>("save");
        QTest::addColumn<int>("mistakes");
        QTest::newRow("empty, then good") << QByteArray() << 0;
        QTest::newRow("a second faulty save") << QByteArrayLiteral("{\"gap\"}") << 1;
        QTest::newRow("good") << QByteArrayLiteral("{\"gap\": 14}") << 0;
    }

    void aSaveJustBeforeTheEndOfTheDelay()
    {
        QFETCH(QByteArray, save);
        QFETCH(int, mistakes);
        // On a machine that stops the test for long, the first mistake can come before the save. Then try again.
        std::optional<Watched> watched;
        for (int i = 0; i < 10; ++i) {
            watched.emplace();
            QVERIFY(watched->isReady);
            watched->watcher->setDebounceInterval(200);
            watched->watcher->setMistakeDelay(500);
            QVERIFY(replaceByRename(watched->path, kFaulty));
            // The watcher reads the file after 200 ms, and the delay ends after 700 ms. The debounce of the next save
            // ends after 780 ms.
            QTest::qWait(580);
            if (watched->mistakes.isEmpty()) {
                break;
            }
        }
        Watched& w = *watched;
        QVERIFY(replaceByRename(w.path, save));
        QTest::qWait(170);
        QCOMPARE(w.mistakes.count(), 0);
        if (save.isEmpty()) {
            QVERIFY(replaceByRename(w.path, kGood));
        }
        QTRY_COMPARE(w.mistakes.count() + w.good.count(), 1);
        w.waitForALateMistake();
        QCOMPARE(w.mistakes.count(), mistakes);
        QCOMPARE(w.good.count(), 1 - mistakes);
        if (mistakes > 0) {
            QCOMPARE(w.mistakes.at(0).at(0).value<SettingsFileMistake>().reason, QStringLiteral("a colon is missing"));
        }
    }

    void aFileThatCanBeOpenedAgain()
    {
        if (::geteuid() == 0) {
            QSKIP("root can open each file");
        }
        Watched w;
        QVERIFY(w.isReady);
        QVERIFY(QFile::setPermissions(w.path, {}));
        QTRY_COMPARE(w.mistakes.count(), 1);
        QCOMPARE(w.mistakes.at(0).at(0).value<SettingsFileMistake>().reason,
                 QStringLiteral("the file cannot be opened"));
        QVERIFY(QFile::setPermissions(w.path, QFile::ReadOwner | QFile::WriteOwner));
        QTRY_COMPARE(w.good.count(), 1);
        QCOMPARE(w.mistakes.count(), 1);
    }

    void aMistakeAtTheStart()
    {
        Watched w(kFaulty);
        QVERIFY(w.isReady);
        QTest::qWait(kQuietMs);
        QCOMPARE(w.mistakes.count(), 0);
        w.watcher->setHeld(true);
        w.watcher->recheck();
        QTest::qWait(kQuietMs);
        QCOMPARE(w.mistakes.count(), 0);
        w.watcher->setHeld(false);
        QCOMPARE(w.mistakes.count(), 0);
        QTRY_COMPARE(w.mistakes.count(), 1);
        QTest::qWait(kQuietMs);
        QCOMPARE(w.mistakes.count(), 1);
    }

    void aRecheckAfterASaveGivesItOneTime()
    {
        Watched w;
        QVERIFY(w.isReady);
        // recheck() comes before the debounce of the save ends.
        w.watcher->setDebounceInterval(kQuietMs);
        w.watcher->setMistakeDelay(0);
        QVERIFY(replaceByRename(w.path, "{\"gap\": 12}"));
        w.watcher->recheck();
        QCOMPARE(w.good.count(), 1);
        QTest::qWait(kQuietMs * 2);
        QCOMPARE(w.good.count(), 1);
        QVERIFY(replaceByRename(w.path, kFaulty));
        w.watcher->recheck();
        QTRY_COMPARE(w.mistakes.count(), 1);
        QTest::qWait(kQuietMs * 2);
        QCOMPARE(w.mistakes.count(), 1);
        // Without a change of the file, it still handles the file.
        w.watcher->recheck();
        QTRY_COMPARE(w.mistakes.count(), 2);
    }

    void aFileThatStaysEmptyIsAMistake()
    {
        Watched w;
        QVERIFY(w.isReady);
        QVERIFY(writeInPlace(w.path, QByteArray()));
        QTRY_COMPARE(w.mistakes.count(), 1);
        QCOMPARE(w.mistakes.at(0).at(0).value<SettingsFileMistake>().reason, QStringLiteral("the file is empty"));
    }

    void aRemovedFile()
    {
        Watched w;
        QVERIFY(w.isReady);
        QVERIFY(QFile::remove(w.path));
        QTRY_COMPARE(w.removed.count(), 1);
        QCOMPARE(w.mistakes.count(), 0);
        QVERIFY(writeInPlace(w.path, kGood));
        QTRY_COMPARE(w.good.count(), 1);
        // A save that removes the file first.
        w.watcher->setMistakeDelay(kLongDelayMs);
        QVERIFY(QFile::remove(w.path));
        QTest::qWait(kDebounceMs * 5);
        QVERIFY(writeInPlace(w.path, kGood));
        QTRY_COMPARE(w.good.count(), 2);
        w.waitForALateMistake();
        QCOMPARE(w.removed.count(), 1);
    }

    void aMistakeDuringAHoldComesAfterIt()
    {
        Watched w;
        QVERIFY(w.isReady);
        w.watcher->setHeld(true);
        QVERIFY(replaceByRename(w.path, kFaulty));
        QTest::qWait(kQuietMs);
        QCOMPARE(w.mistakes.count(), 0);
        w.watcher->setHeld(false);
        QTRY_COMPARE(w.mistakes.count(), 1);
    }

    void aMistakeThatIsGoneAfterTheHoldGivesNothing()
    {
        Watched w;
        QVERIFY(w.isReady);
        w.watcher->setHeld(true);
        QVERIFY(replaceByRename(w.path, kFaulty));
        QTest::qWait(kDebounceMs * 5);
        QVERIFY(replaceByRename(w.path, "{\"gap\": 16}"));
        QTest::qWait(kQuietMs);
        QCOMPARE(w.good.count(), 0);
        w.watcher->setHeld(false);
        QCOMPARE(w.good.count(), 1);
        QTest::qWait(kQuietMs);
        QCOMPARE(w.good.count(), 1);
        QCOMPARE(w.mistakes.count(), 0);
        // Nothing changed in the second hold.
        w.watcher->setHeld(true);
        w.watcher->setHeld(false);
        QCOMPARE(w.good.count(), 1);
    }

    // The hold ends before the watch told the second save.
    void aHoldGivesTheFileOneTime()
    {
        Watched w;
        QVERIFY(w.isReady);
        w.watcher->setDebounceInterval(200);
        w.watcher->setHeld(true);
        QVERIFY(replaceByRename(w.path, "{\"gap\": 16}"));
        QTest::qWait(500);
        QVERIFY(replaceByRename(w.path, "{\"gap\": 17}"));
        w.watcher->setHeld(false);
        QCOMPARE(w.good.count(), 1);
        QCOMPARE(w.good.at(0).at(0).toJsonObject().value(QLatin1String("gap")).toInt(), 17);
        QTest::qWait(kQuietMs);
        QCOMPARE(w.good.count(), 1);
    }

    // A slot can delete the watcher, also when a good save comes just before the end of the delay.
    void aSlotDeletesTheWatcher()
    {
        Watched w;
        QVERIFY(w.isReady);
        w.watcher->setDebounceInterval(200);
        w.watcher->setMistakeDelay(500);
        connect(w.watcher.get(), &SettingsFileWatcher::settingsRead, w.watcher.get(), [&w] {
            w.watcher->deleteLater();
            w.watcher.release();
        });
        QVERIFY(replaceByRename(w.path, kFaulty));
        QTest::qWait(580);
        QVERIFY(replaceByRename(w.path, kGood));
        QTRY_VERIFY(!w.watcher);
        QCOMPARE(w.good.count(), 1);
        QTest::qWait(kQuietMs);
    }

    void aHoldDuringTheWaitKeepsTheMistake()
    {
        Watched w;
        QVERIFY(w.isReady);
        w.watcher->setMistakeDelay(kLongDelayMs);
        QVERIFY(replaceByRename(w.path, kFaulty));
        QTest::qWait(kDebounceMs * 5);
        w.watcher->setHeld(true);
        w.waitForALateMistake();
        QCOMPARE(w.mistakes.count(), 0);
        w.watcher->setHeld(false);
        QTRY_COMPARE(w.mistakes.count(), 1);
    }
};

QTEST_GUILESS_MAIN(TestSettingsFile)
#include "test_settingsfile.moc"
