// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPaths/TreeMove.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

namespace {
void writeFile(const QString& path, const QByteArray& content)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(content);
}

QByteArray readFile(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
} // namespace

class TestTreeMove : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void movesEveryFileAndRemovesTheEmptiedTree()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString from = root.filePath(QStringLiteral("old"));
        const QString to = root.filePath(QStringLiteral("new/app"));
        writeFile(from + QStringLiteral("/config.json"), "config");
        writeFile(from + QStringLiteral("/themes/dusk.json"), "dusk");
        writeFile(from + QStringLiteral("/.hidden"), "hidden");
        QDir().mkpath(from + QStringLiteral("/empty/deeper"));

        PhosphorPaths::moveTreeContents(from, to);

        QCOMPARE(readFile(to + QStringLiteral("/config.json")), QByteArrayLiteral("config"));
        QCOMPARE(readFile(to + QStringLiteral("/themes/dusk.json")), QByteArrayLiteral("dusk"));
        QCOMPARE(readFile(to + QStringLiteral("/.hidden")), QByteArrayLiteral("hidden"));
        QVERIFY(!QFileInfo::exists(from));
    }

    void leavesAFileTheNewPlaceAlreadyHas()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString from = root.filePath(QStringLiteral("old"));
        const QString to = root.filePath(QStringLiteral("new"));
        writeFile(from + QStringLiteral("/config.json"), "old");
        writeFile(from + QStringLiteral("/other.json"), "other");
        writeFile(to + QStringLiteral("/config.json"), "new");

        PhosphorPaths::moveTreeContents(from, to);

        QCOMPARE(readFile(to + QStringLiteral("/config.json")), QByteArrayLiteral("new"));
        QCOMPARE(readFile(to + QStringLiteral("/other.json")), QByteArrayLiteral("other"));
        // The source that was not moved keeps its folder.
        QCOMPARE(readFile(from + QStringLiteral("/config.json")), QByteArrayLiteral("old"));
        QVERIFY(!QFileInfo::exists(from + QStringLiteral("/other.json")));
    }

    /// The file that tells a complete move goes last, and only when all others moved.
    void theLastFileWaitsForTheOthers()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString from = root.filePath(QStringLiteral("old"));
        const QString to = root.filePath(QStringLiteral("new"));
        const QString last = QStringLiteral("config.json");
        writeFile(from + QStringLiteral("/config.json"), "config");
        writeFile(from + QStringLiteral("/themes/dusk.json"), "dusk");
        writeFile(from + QStringLiteral("/a.json"), "a");
        // A file stands in the way of the directory.
        writeFile(to + QStringLiteral("/themes"), "x");

        QVERIFY(!PhosphorPaths::moveTreeContents(from, to, last));
        QVERIFY(!QFileInfo::exists(to + QStringLiteral("/config.json")));
        QCOMPARE(readFile(from + QStringLiteral("/config.json")), QByteArrayLiteral("config"));
        QCOMPARE(readFile(from + QStringLiteral("/themes/dusk.json")), QByteArrayLiteral("dusk"));
        QCOMPARE(readFile(to + QStringLiteral("/a.json")), QByteArrayLiteral("a"));

        QVERIFY(QFile::remove(to + QStringLiteral("/themes")));
        QVERIFY(PhosphorPaths::moveTreeContents(from, to, last));
        QCOMPARE(readFile(to + QStringLiteral("/config.json")), QByteArrayLiteral("config"));
        QCOMPARE(readFile(to + QStringLiteral("/themes/dusk.json")), QByteArrayLiteral("dusk"));
        QVERIFY(!QFileInfo::exists(from));
    }

    /// A config file can be a relative link into a folder of the user.
    void aRelativeLinkKeepsItsTarget()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString from = root.filePath(QStringLiteral("old"));
        const QString to = root.filePath(QStringLiteral("deeper/new"));
        writeFile(root.filePath(QStringLiteral("dotfiles/config.json")), "mine");
        QVERIFY(QDir().mkpath(from));
        QVERIFY(QFile::link(QStringLiteral("../dotfiles/config.json"), from + QStringLiteral("/config.json")));

        QVERIFY(PhosphorPaths::moveTreeContents(from, to));
        QCOMPARE(readFile(to + QStringLiteral("/config.json")), QByteArrayLiteral("mine"));
        QVERIFY(QFileInfo(to + QStringLiteral("/config.json")).isSymLink());
        QVERIFY(!QFileInfo::exists(from));
    }

    void aLinkIntoTheTreeFollowsItsTarget_data()
    {
        QTest::addColumn<QString>("link");
        QTest::addColumn<QString>("last");
        QTest::addColumn<bool>("isAbsolute");
        // The two names around the target, so that one link moves before it and one after it in any order.
        for (const QString& link : {QStringLiteral("a.json"), QStringLiteral("z.json"), QStringLiteral("sub/a.json")}) {
            for (const bool isAbsolute : {false, true}) {
                const QByteArray name = link.toUtf8() + (isAbsolute ? " absolute" : " relative");
                QTest::newRow(QByteArray(name + " link last").constData()) << link << link << isAbsolute;
                QTest::newRow(QByteArray(name + " target last").constData())
                    << link << QStringLiteral("profiles/main.json") << isAbsolute;
                QTest::newRow(QByteArray(name + " no order").constData()) << link << QString() << isAbsolute;
            }
        }
    }

    /// The target moves too, so the link must not point to the old place.
    void aLinkIntoTheTreeFollowsItsTarget()
    {
        QFETCH(QString, link);
        QFETCH(QString, last);
        QFETCH(bool, isAbsolute);
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString from = root.filePath(QStringLiteral("old"));
        const QString to = root.filePath(QStringLiteral("deeper/new"));
        const QString target = from + QStringLiteral("/profiles/main.json");
        writeFile(target, "main");
        const QDir directory = QFileInfo(from + QLatin1Char('/') + link).dir();
        QVERIFY(QDir().mkpath(directory.path()));
        QVERIFY(QFile::link(isAbsolute ? target : directory.relativeFilePath(target), from + QLatin1Char('/') + link));

        QVERIFY(PhosphorPaths::moveTreeContents(from, to, last));
        QVERIFY(QFileInfo(to + QLatin1Char('/') + link).isSymLink());
        QCOMPARE(readFile(to + QLatin1Char('/') + link), QByteArrayLiteral("main"));
        QVERIFY(!QFileInfo::exists(from));
    }

    /// The target moved, then the move stopped. The link that waits points to nothing until the next run.
    void aLinkWhoseTargetMovedBeforeAStopMovesLater()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString from = root.filePath(QStringLiteral("old"));
        const QString to = root.filePath(QStringLiteral("new"));
        const QString last = QStringLiteral("config.json");
        writeFile(from + QStringLiteral("/profiles/main.json"), "main");
        writeFile(from + QStringLiteral("/themes/dusk.json"), "dusk");
        QVERIFY(QFile::link(QStringLiteral("profiles/main.json"), from + QStringLiteral("/config.json")));
        writeFile(to + QStringLiteral("/themes"), "x");

        QVERIFY(!PhosphorPaths::moveTreeContents(from, to, last));
        QVERIFY(!QFileInfo(to + QStringLiteral("/config.json")).isSymLink());

        QVERIFY(QFile::remove(to + QStringLiteral("/themes")));
        QVERIFY(PhosphorPaths::moveTreeContents(from, to, last));
        QCOMPARE(readFile(to + QStringLiteral("/config.json")), QByteArrayLiteral("main"));
        QVERIFY(!QFileInfo::exists(from));
    }

    /// The disk of the user is away. Such a link must not stop the move for good.
    void aLinkToNothingMoves()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString from = root.filePath(QStringLiteral("old"));
        const QString to = root.filePath(QStringLiteral("deeper/new"));
        const QString gone = root.filePath(QStringLiteral("disk/gone.json"));
        writeFile(from + QStringLiteral("/config.json"), "config");
        QVERIFY(QFile::link(gone, from + QStringLiteral("/absolute.json")));
        QVERIFY(QFile::link(QStringLiteral("../disk/gone.json"), from + QStringLiteral("/relative.json")));

        QVERIFY(PhosphorPaths::moveTreeContents(from, to, QStringLiteral("config.json")));
        QCOMPARE(readFile(to + QStringLiteral("/config.json")), QByteArrayLiteral("config"));
        QCOMPARE(QFileInfo(to + QStringLiteral("/absolute.json")).readSymLink(), gone);
        QCOMPARE(QFileInfo(to + QStringLiteral("/relative.json")).readSymLink(), gone);
        QVERIFY(!QFileInfo::exists(from));
    }

    /// The directory itself is a link into a folder of the user. Its links count from the real place.
    void linksInALinkedTreeKeepTheirTargets()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString real = root.filePath(QStringLiteral("dotfiles/app"));
        const QString from = root.filePath(QStringLiteral("config/old"));
        const QString to = root.filePath(QStringLiteral("config/suite/new"));
        writeFile(root.filePath(QStringLiteral("dotfiles/shared/theme.json")), "theme");
        writeFile(real + QStringLiteral("/main.json"), "main");
        QVERIFY(QDir().mkpath(root.filePath(QStringLiteral("config"))));
        QVERIFY(QFile::link(real, from));
        QVERIFY(QFile::link(QStringLiteral("../shared/theme.json"), real + QStringLiteral("/theme.json")));
        QVERIFY(QFile::link(QStringLiteral("../app/main.json"), real + QStringLiteral("/config.json")));
        QVERIFY(QFile::link(from + QStringLiteral("/main.json"), real + QStringLiteral("/given.json")));
        QVERIFY(QFile::link(real + QStringLiteral("/main.json"), real + QStringLiteral("/real.json")));

        QVERIFY(PhosphorPaths::moveTreeContents(from, to));
        QCOMPARE(readFile(to + QStringLiteral("/theme.json")), QByteArrayLiteral("theme"));
        QCOMPARE(readFile(to + QStringLiteral("/config.json")), QByteArrayLiteral("main"));
        QCOMPARE(readFile(to + QStringLiteral("/given.json")), QByteArrayLiteral("main"));
        QCOMPARE(readFile(to + QStringLiteral("/real.json")), QByteArrayLiteral("main"));
        QVERIFY(QDir(real).isEmpty(QDir::AllEntries | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot));
    }

    void aLinkToADirectoryMoves()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString from = root.filePath(QStringLiteral("old"));
        const QString to = root.filePath(QStringLiteral("deeper/new"));
        writeFile(from + QStringLiteral("/themes/dusk/theme.json"), "dusk");
        writeFile(root.filePath(QStringLiteral("mine/pack.json")), "pack");
        QVERIFY(QFile::link(QStringLiteral("themes/dusk"), from + QStringLiteral("/current")));
        QVERIFY(QFile::link(QStringLiteral("../mine"), from + QStringLiteral("/pack")));
        // This file is reached through a link that moves too.
        QVERIFY(QFile::link(QStringLiteral("pack/pack.json"), from + QStringLiteral("/config.json")));

        QVERIFY(PhosphorPaths::moveTreeContents(from, to, QStringLiteral("config.json")));
        QVERIFY(QFileInfo(to + QStringLiteral("/current")).isSymLink());
        QCOMPARE(readFile(to + QStringLiteral("/current/theme.json")), QByteArrayLiteral("dusk"));
        QVERIFY(QFileInfo(to + QStringLiteral("/pack")).isSymLink());
        QCOMPARE(readFile(to + QStringLiteral("/pack/pack.json")), QByteArrayLiteral("pack"));
        QCOMPARE(readFile(to + QStringLiteral("/config.json")), QByteArrayLiteral("pack"));
        QCOMPARE(readFile(root.filePath(QStringLiteral("mine/pack.json"))), QByteArrayLiteral("pack"));
        QVERIFY(!QFileInfo::exists(from));
    }

    /// The system follows a link before it goes up from it. The names around the links give both orders.
    void aLinkIsReadAsTheSystemReadsIt_data()
    {
        QTest::addColumn<QString>("link");
        QTest::newRow("before the directory link") << QStringLiteral("a.json");
        QTest::newRow("after the directory link") << QStringLiteral("z.json");
        QTest::newRow("in a directory") << QStringLiteral("sub/a.json");
    }
    void aLinkIsReadAsTheSystemReadsIt()
    {
        QFETCH(QString, link);
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString from = root.filePath(QStringLiteral("config/old"));
        const QString to = root.filePath(QStringLiteral("config/suite/new"));
        const QString up = QFileInfo(link).path() == QLatin1String(".") ? QString() : QStringLiteral("../");
        writeFile(root.filePath(QStringLiteral("ext/themes/dusk/pack.json")), "pack");
        writeFile(root.filePath(QStringLiteral("ext/themes/common.json")), "outside");
        writeFile(from + QStringLiteral("/common.json"), "inside");
        QVERIFY(QDir().mkpath(from + QStringLiteral("/sub")));
        QVERIFY(QFile::link(root.filePath(QStringLiteral("ext/themes/dusk")), from + QStringLiteral("/pack")));
        // Another name of the directory above the tree.
        QVERIFY(QFile::link(root.filePath(QStringLiteral("config")), root.filePath(QStringLiteral("cfg"))));
        QVERIFY(QFile::link(up + QStringLiteral("pack/../common.json"), from + QLatin1Char('/') + link));
        const QString alias = link + QStringLiteral("-alias");
        QVERIFY(QFile::link(root.filePath(QStringLiteral("cfg/old/pack/pack.json")), from + QLatin1Char('/') + alias));
        const QString direct = link + QStringLiteral("-direct");
        QVERIFY(QFile::link(root.filePath(QStringLiteral("cfg/old/common.json")), from + QLatin1Char('/') + direct));

        QVERIFY(PhosphorPaths::moveTreeContents(from, to));
        QCOMPARE(readFile(to + QLatin1Char('/') + link), QByteArrayLiteral("outside"));
        QCOMPARE(readFile(to + QLatin1Char('/') + alias), QByteArrayLiteral("pack"));
        QCOMPARE(readFile(to + QLatin1Char('/') + direct), QByteArrayLiteral("inside"));
        QVERIFY(!QFileInfo::exists(from));
    }

    /// An app moves more than one tree. A link from one into another follows it, whichever moves first.
    void aLinkIntoAnotherMovedTreeFollowsIt()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString a = root.filePath(QStringLiteral("app/a"));
        const QString b = root.filePath(QStringLiteral("app/b"));
        const QString newA = root.filePath(QStringLiteral("suite/deeper/a"));
        const QString newB = root.filePath(QStringLiteral("suite/other"));
        const QList<std::pair<QString, QString>> trees{{a, newA}, {b, newB}};
        writeFile(a + QStringLiteral("/a.json"), "a");
        writeFile(b + QStringLiteral("/b.json"), "b");
        QVERIFY(QFile::link(QStringLiteral("../b/b.json"), a + QStringLiteral("/relative.json")));
        QVERIFY(QFile::link(b + QStringLiteral("/b.json"), a + QStringLiteral("/absolute.json")));
        QVERIFY(QFile::link(QStringLiteral("../a/a.json"), b + QStringLiteral("/relative.json")));
        QVERIFY(QFile::link(a + QStringLiteral("/a.json"), b + QStringLiteral("/absolute.json")));

        for (const auto& [from, to] : trees) {
            QVERIFY(PhosphorPaths::moveTreeContents(from, to, QString(), trees));
            QVERIFY(!QFileInfo::exists(from));
        }
        QCOMPARE(readFile(newA + QStringLiteral("/relative.json")), QByteArrayLiteral("b"));
        QCOMPARE(readFile(newA + QStringLiteral("/absolute.json")), QByteArrayLiteral("b"));
        QCOMPARE(readFile(newB + QStringLiteral("/relative.json")), QByteArrayLiteral("a"));
        QCOMPARE(readFile(newB + QStringLiteral("/absolute.json")), QByteArrayLiteral("a"));
    }

    void doesNothingWithoutASourceTree()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString to = root.filePath(QStringLiteral("new"));
        PhosphorPaths::moveTreeContents(root.filePath(QStringLiteral("missing")), to);
        PhosphorPaths::moveTreeContents(QString(), to);
        QVERIFY(!QFileInfo::exists(to));
    }
};

QTEST_GUILESS_MAIN(TestTreeMove)
#include "test_tree_move.moc"
