// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPaths/SuiteDirectories.h>

#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

class TestSuiteDirectories : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        PhosphorPaths::setAppDirectoryName(QStringLiteral("pathstest"));
    }

    void onlyOneDirectoryNameIsValid()
    {
        QVERIFY(PhosphorPaths::isValidDirectoryName(QStringLiteral("example-app")));
        QVERIFY(PhosphorPaths::isValidDirectoryName(QStringLiteral("my app.v2")));
        const QStringList refused{QString(),
                                  QStringLiteral("   "),
                                  QStringLiteral("."),
                                  QStringLiteral(".."),
                                  QStringLiteral("../etc/passwd"),
                                  QStringLiteral("foo/bar"),
                                  QStringLiteral("/etc"),
                                  QStringLiteral("a\\b"),
                                  QStringLiteral("line\nbreak"),
                                  QString(QStringLiteral("nul")) + QChar(0)};
        for (const QString& name : refused) {
            QVERIFY2(!PhosphorPaths::isValidDirectoryName(name), qPrintable(name));
        }
    }

    void sharedTreesSitUnderTheSuiteFolder()
    {
        QCOMPARE(PhosphorPaths::suiteDirectoryName(), QStringLiteral("phosphor-works"));
        QCOMPARE(PhosphorPaths::commonDataSubdir(QStringLiteral("layouts")), QStringLiteral("phosphor-works/layouts"));
        QCOMPARE(PhosphorPaths::commonDataSubdir(QStringLiteral("shaders/surface")),
                 QStringLiteral("phosphor-works/shaders/surface"));
    }

    void appFilesSitInTheAppsFolder()
    {
        QCOMPARE(PhosphorPaths::appDirectoryName(), QStringLiteral("pathstest"));
        QCOMPARE(PhosphorPaths::appSubdir(), QStringLiteral("phosphor-works/pathstest"));
        const QString suffix = QStringLiteral("/phosphor-works/pathstest");
        QCOMPARE(PhosphorPaths::appConfigDir(),
                 QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + suffix);
        QCOMPARE(PhosphorPaths::appDataDir(),
                 QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + suffix);
        QCOMPARE(PhosphorPaths::appStateDir(),
                 QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation) + suffix);
        QCOMPARE(PhosphorPaths::appCacheDir(),
                 QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + suffix);
    }

    void packagesSitInTheAppsDataAndTheirLockBesideItsConfig()
    {
        QCOMPARE(PhosphorPaths::appPackagesSubdir(), QStringLiteral("phosphor-works/pathstest/packages"));
        QCOMPARE(PhosphorPaths::appPackagesDir(),
                 QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                     + QStringLiteral("/phosphor-works/pathstest/packages"));
        QCOMPARE(PhosphorPaths::appPackagesLockFile(),
                 QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
                     + QStringLiteral("/phosphor-works/pathstest/packages.lock.json"));
    }

    void crossAppLookupsValidateAndRespectStateHome()
    {
        QCOMPARE(PhosphorPaths::appDataSubdirFor(QStringLiteral("example-app")),
                 QStringLiteral("phosphor-works/example-app"));
        QCOMPARE(PhosphorPaths::appStateDirFor(QStringLiteral("example-app")),
                 QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation)
                     + QStringLiteral("/phosphor-works/example-app"));

        const QStringList refused{QString(),
                                  QStringLiteral("   "),
                                  QStringLiteral("."),
                                  QStringLiteral(".."),
                                  QStringLiteral("../escape"),
                                  QStringLiteral("foo/bar"),
                                  QStringLiteral("/etc"),
                                  QStringLiteral("a\\b"),
                                  QStringLiteral("line\nbreak"),
                                  QString(QStringLiteral("nul")) + QChar(0)};
        for (const QString& name : refused) {
            QVERIFY2(PhosphorPaths::appDataSubdirFor(name).isEmpty(), qPrintable(name));
            QVERIFY2(PhosphorPaths::appStateDirFor(name).isEmpty(), qPrintable(name));
            QVERIFY2(PhosphorPaths::appConfigDirFor(name).isEmpty(), qPrintable(name));
        }

        QTemporaryDir stateHome;
        QVERIFY(stateHome.isValid());
        const bool hadStateEnv = qEnvironmentVariableIsSet("XDG_STATE_HOME");
        const QByteArray oldStateEnv = qgetenv("XDG_STATE_HOME");
        const auto restore = qScopeGuard([&] {
            if (hadStateEnv) {
                qputenv("XDG_STATE_HOME", oldStateEnv);
            } else {
                qunsetenv("XDG_STATE_HOME");
            }
            QStandardPaths::setTestModeEnabled(true);
        });
        QStandardPaths::setTestModeEnabled(false);
        qputenv("XDG_STATE_HOME", stateHome.path().toUtf8());

        QCOMPARE(PhosphorPaths::appStateDirFor(QStringLiteral("other-app")),
                 stateHome.path() + QStringLiteral("/phosphor-works/other-app"));
        QVERIFY(PhosphorPaths::appStateDirFor(QStringLiteral("..")).isEmpty());
    }

    void theConfigOfAnotherAppIsInConfigHomeOrInTheHome()
    {
        const auto keep = [](const char* name) {
            const bool had = qEnvironmentVariableIsSet(name);
            return qScopeGuard([name, had, old = qgetenv(name)] {
                if (had) {
                    qputenv(name, old);
                } else {
                    qunsetenv(name);
                }
            });
        };
        const auto keepConfigHome = keep("XDG_CONFIG_HOME");
        const auto keepHome = keep("HOME");
        const auto testMode = qScopeGuard([] {
            QStandardPaths::setTestModeEnabled(true);
        });
        QStandardPaths::setTestModeEnabled(false);
        QTemporaryDir configHome;
        QTemporaryDir home;
        QVERIFY(configHome.isValid() && home.isValid());
        qputenv("HOME", home.path().toUtf8());

        qputenv("XDG_CONFIG_HOME", configHome.path().toUtf8());
        QCOMPARE(PhosphorPaths::appConfigDirFor(QStringLiteral("other-app")),
                 configHome.path() + QStringLiteral("/phosphor-works/other-app"));
        // The app's own name gives its own directory.
        QCOMPARE(PhosphorPaths::appConfigDirFor(QStringLiteral("pathstest")), PhosphorPaths::appConfigDir());

        qunsetenv("XDG_CONFIG_HOME");
        QCOMPARE(PhosphorPaths::appConfigDirFor(QStringLiteral("other-app")),
                 home.path() + QStringLiteral("/.config/phosphor-works/other-app"));
    }
};

QTEST_GUILESS_MAIN(TestSuiteDirectories)
#include "test_suite_directories.moc"
