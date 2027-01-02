// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPaths/SuiteDirectories.h>
#include <PhosphorPaths/Translations.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLatin1String>
#include <QLocale>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QTranslator>
#include <QtGlobal>

#include <memory>
#include <optional>

namespace {

/// Writes a catalog QTranslator loads: the .qm magic and a language block,
/// with no messages.
bool writeCatalog(const QString& path)
{
    static const char magic[] = {'\x3c', '\xb8', '\x64', '\x18', '\xca', '\xef', '\x9c', '\x95',
                                 '\xcd', '\x21', '\x1c', '\xbf', '\x60', '\xa1', '\xbd', '\xdd'};
    QByteArray bytes(magic, sizeof(magic));
    // The language block: its tag, its length (big-endian) and "de".
    bytes.append('\xa7');
    bytes.append(QByteArray("\x00\x00\x00\x02", 4));
    bytes.append("de");
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

/// The files of the translators installed on the application, oldest first.
QStringList installedCatalogs()
{
    QStringList files;
    const QList<QTranslator*> translators =
        QCoreApplication::instance()->findChildren<QTranslator*>(Qt::FindDirectChildrenOnly);
    for (const QTranslator* translator : translators) {
        files.append(QFileInfo(translator->filePath()).canonicalFilePath());
    }
    return files;
}

/// Sets or removes a variable of the environment, and puts the old state back at the end.
class ScopedEnv
{
public:
    ScopedEnv(const char* name, const std::optional<QByteArray>& value)
        : m_name(name)
    {
        if (qEnvironmentVariableIsSet(name)) {
            m_old = qgetenv(name);
        }
        set(value);
    }
    ~ScopedEnv()
    {
        set(m_old);
    }
    Q_DISABLE_COPY_MOVE(ScopedEnv)

private:
    void set(const std::optional<QByteArray>& value)
    {
        if (value) {
            qputenv(m_name, *value);
        } else {
            qunsetenv(m_name);
        }
    }

    const char* m_name;
    std::optional<QByteArray> m_old;
};

} // namespace

class TestTranslations : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        PhosphorPaths::setAppDirectoryName(QStringLiteral("example-app"));
        QLocale::setDefault(QLocale(QLocale::German, QLocale::Germany));
    }

    void cleanup()
    {
        // Each test starts with no translator installed.
        const QList<QTranslator*> translators =
            QCoreApplication::instance()->findChildren<QTranslator*>(Qt::FindDirectChildrenOnly);
        for (QTranslator* translator : translators) {
            // Deleted now, not with deleteLater(): no event loop runs between
            // the test functions. The application gives up its child first.
            translator->setParent(nullptr);
            std::unique_ptr<QTranslator> owned(translator);
        }
    }

    void theDirectoriesAreBesideTheProgram()
    {
        const QString programDir = QCoreApplication::applicationDirPath();
        QCOMPARE(PhosphorPaths::appTranslationDirs(),
                 (QStringList{programDir + QStringLiteral("/../share/phosphor-works/example-app/translations"),
                              programDir + QStringLiteral("/.."), programDir + QStringLiteral("/../translations")}));
        QCOMPARE(PhosphorPaths::commonTranslationDirs().value(0),
                 programDir + QStringLiteral("/../share/phosphor-works/translations"));
    }

    /// The package of another app can own the shared catalogs, and its prefix can be another one, as with Nix.
    void theCommonDirectoriesAreAlsoInEachDataFolder()
    {
        QTemporaryDir home;
        QVERIFY(home.isValid());
        const ScopedEnv dataHome("XDG_DATA_HOME", home.path().toUtf8());
        const ScopedEnv dataDirs("XDG_DATA_DIRS", "/first/share:/second/share");
        QCOMPARE(PhosphorPaths::commonTranslationDirs(),
                 (QStringList{QCoreApplication::applicationDirPath()
                                  + QStringLiteral("/../share/phosphor-works/translations"),
                              home.filePath(QStringLiteral("phosphor-works/translations")),
                              QStringLiteral("/first/share/phosphor-works/translations"),
                              QStringLiteral("/second/share/phosphor-works/translations")}));
    }

    void withNoDataFoldersTheStandardOnesApply_data()
    {
        QTest::addColumn<bool>("isSet");
        QTest::newRow("not set") << false;
        QTest::newRow("empty") << true;
    }

    void withNoDataFoldersTheStandardOnesApply()
    {
        QFETCH(bool, isSet);
        const ScopedEnv dataDirs("XDG_DATA_DIRS", isSet ? std::optional(QByteArray("")) : std::nullopt);
        const QStringList dirs = PhosphorPaths::commonTranslationDirs();
        QCOMPARE(dirs.size(), 4);
        QCOMPARE(dirs.sliced(2),
                 (QStringList{QStringLiteral("/usr/local/share/phosphor-works/translations"),
                              QStringLiteral("/usr/share/phosphor-works/translations")}));
    }

    void aCommonCatalogLoadsFromTheSecondDataFolder()
    {
        QTemporaryDir home;
        QTemporaryDir first;
        QTemporaryDir second;
        QVERIFY(home.isValid() && first.isValid() && second.isValid());
        const ScopedEnv dataHome("XDG_DATA_HOME", home.path().toUtf8());
        const ScopedEnv dataDirs("XDG_DATA_DIRS", (first.path() + QLatin1Char(':') + second.path()).toUtf8());
        const QString subdir = PhosphorPaths::commonDataSubdir(QStringLiteral("translations"));
        QVERIFY(QDir(first.path()).mkpath(subdir) && QDir(second.path()).mkpath(subdir));
        const QString name = QStringLiteral("phosphor-paths-test-%1-shared").arg(QCoreApplication::applicationPid());
        const QString file = QDir(second.filePath(subdir)).filePath(name + QStringLiteral("_de.qm"));
        QVERIFY(writeCatalog(file));

        PhosphorPaths::loadTranslations(QCoreApplication::instance(), {}, {name});
        QCOMPARE(installedCatalogs(), QStringList{QFileInfo(file).canonicalFilePath()});
    }

    void theFirstDirectoryWithTheCatalogWins()
    {
        QTemporaryDir first;
        QTemporaryDir second;
        QVERIFY(first.isValid() && second.isValid());
        // The first directory has no catalog of this name, only of another.
        QVERIFY(writeCatalog(first.filePath(QStringLiteral("other_de.qm"))));
        QVERIFY(writeCatalog(second.filePath(QStringLiteral("example_de.qm"))));
        QVERIFY(writeCatalog(second.filePath(QStringLiteral("other_de.qm"))));

        QVERIFY(PhosphorPaths::installTranslationCatalog(QCoreApplication::instance(), QStringLiteral("example"),
                                                         {first.path(), second.path()}));
        QVERIFY(PhosphorPaths::installTranslationCatalog(QCoreApplication::instance(), QStringLiteral("other"),
                                                         {first.path(), second.path()}));

        QCOMPARE(installedCatalogs(),
                 (QStringList{QFileInfo(second.filePath(QStringLiteral("example_de.qm"))).canonicalFilePath(),
                              QFileInfo(first.filePath(QStringLiteral("other_de.qm"))).canonicalFilePath()}));
    }

    void aMissingCatalogInstallsNothing()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(writeCatalog(dir.filePath(QStringLiteral("example_fr.qm"))));

        QVERIFY(!PhosphorPaths::installTranslationCatalog(QCoreApplication::instance(), QStringLiteral("example"),
                                                          {dir.path(), dir.filePath(QStringLiteral("missing"))}));
        QVERIFY(installedCatalogs().isEmpty());
    }

    void loadTranslationsInstallsTheAppCatalogsThenTheCommonOnes()
    {
        // `<program dir>/../translations` is the third app directory, and the
        // common directory is under `<program dir>/../share`. The test writes
        // one catalog in each, in the build tree. At the end it removes the
        // catalogs and the topmost directory of each path that it made.
        const QString programDir = QCoreApplication::applicationDirPath();
        const QString appDir = programDir + QStringLiteral("/../translations");
        const QString commonDir = programDir + QStringLiteral("/../share/phosphor-works/translations");
        const QString scratch =
            QStringLiteral("phosphor-paths-test-") + QString::number(QCoreApplication::applicationPid());
        const QString appName = scratch + QStringLiteral("-app");
        const QString commonName = scratch + QStringLiteral("-common");
        // The topmost directory of each path that does not exist yet.
        QStringList madeDirs;
        for (const QString& target : {appDir, commonDir}) {
            QString top;
            for (QString dir = QDir::cleanPath(target); !QFileInfo::exists(dir); dir = QFileInfo(dir).path()) {
                top = dir;
            }
            if (!top.isEmpty()) {
                madeDirs.append(top);
            }
        }
        const QString appFile = QDir(appDir).filePath(appName + QStringLiteral("_de.qm"));
        const QString commonFile = QDir(commonDir).filePath(commonName + QStringLiteral("_de.qm"));
        const auto removeFiles = qScopeGuard([&] {
            QFile::remove(appFile);
            QFile::remove(commonFile);
            for (const QString& made : std::as_const(madeDirs)) {
                QDir(made).removeRecursively();
            }
        });
        QVERIFY(QDir().mkpath(appDir) && QDir().mkpath(commonDir));
        QVERIFY(writeCatalog(appFile));
        QVERIFY(writeCatalog(commonFile));

        PhosphorPaths::loadTranslations(QCoreApplication::instance(), {appName, scratch + QStringLiteral("-missing")},
                                        {commonName});

        QCOMPARE(installedCatalogs(),
                 (QStringList{QFileInfo(appFile).canonicalFilePath(), QFileInfo(commonFile).canonicalFilePath()}));
    }

    void loggingIsSilentByDefaultAndLogsWhenDebugIsEnabled()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(writeCatalog(dir.filePath(QStringLiteral("example_de.qm"))));

        static QStringList captured;
        static QtMessageHandler previousHandler = nullptr;
        captured.clear();
        previousHandler = qInstallMessageHandler([](QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
            if (ctx.category && QLatin1String(ctx.category) == QLatin1String("phosphorpaths.translations")) {
                captured.append(msg);
                return;
            }
            if (previousHandler) {
                previousHandler(type, ctx, msg);
            }
        });
        const auto restore = qScopeGuard([] {
            qInstallMessageHandler(previousHandler);
            previousHandler = nullptr;
            QLoggingCategory::setFilterRules(QString());
        });

        // Default threshold is QtInfoMsg, so neither a loaded catalog nor a
        // missing one writes debug output to stderr.
        QVERIFY(PhosphorPaths::installTranslationCatalog(QCoreApplication::instance(), QStringLiteral("example"),
                                                         {dir.path()}));
        QVERIFY(!PhosphorPaths::installTranslationCatalog(QCoreApplication::instance(), QStringLiteral("missing"),
                                                          {dir.path()}));
        QVERIFY2(captured.isEmpty(), qPrintable(captured.join(QLatin1Char('\n'))));

        // Enabling debug for the category still surfaces both trace lines.
        QLoggingCategory::setFilterRules(QStringLiteral("phosphorpaths.translations.debug=true"));
        QVERIFY(PhosphorPaths::installTranslationCatalog(QCoreApplication::instance(), QStringLiteral("example"),
                                                         {dir.path()}));
        QVERIFY(!PhosphorPaths::installTranslationCatalog(QCoreApplication::instance(), QStringLiteral("missing"),
                                                          {dir.path()}));
        QCOMPARE(captured.size(), 2);
        QVERIFY(captured.at(0).contains(QLatin1String("Loaded")));
        QVERIFY(captured.at(1).contains(QLatin1String("No")));
    }
};

QTEST_GUILESS_MAIN(TestTranslations)
#include "test_translations.moc"
