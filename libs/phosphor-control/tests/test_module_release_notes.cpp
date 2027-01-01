// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorControl/ApplicationController.h>
#include <PhosphorControl/ModuleHost.h>
#include <PhosphorControl/ModuleReleaseNotes.h>
#include <PhosphorFsLoader/ReleaseNotes.h>

#include "module_fixtures.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QVariantMap>

#include <memory>

using namespace PhosphorControl;
using PhosphorControlTest::fixturePath;
using State = ModuleHost::ModuleState;

namespace {

const QLatin1String StagingPrefix("test_module_release_notes-");

bool makeOwnerWritable(const QString& path)
{
    const QFileDevice::Permissions mode = QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
        | QFileDevice::ReadGroup | QFileDevice::ExeGroup | QFileDevice::ReadOther | QFileDevice::ExeOther;
    return QFile::setPermissions(path, mode)
        && !(QFile::permissions(path) & (QFileDevice::WriteGroup | QFileDevice::WriteOther));
}

QString stagingTemplate(const QString& name)
{
    QDir().mkpath(QStringLiteral(PHOSPHOR_CONTROL_STAGING_DIR));
    return QStringLiteral(PHOSPHOR_CONTROL_STAGING_DIR "/") + StagingPrefix + name + QLatin1Char('-')
        + QString::number(QCoreApplication::applicationPid()) + QStringLiteral("-XXXXXX");
}

bool stageFixtures(const QString& dir, const QStringList& variants)
{
    if (!makeOwnerWritable(dir)) {
        return false;
    }
    for (const QString& variant : variants) {
        const QString src = fixturePath(variant);
        const QString dst = dir + QLatin1Char('/') + variant + QStringLiteral(".so");
        if (!QFile::copy(src, dst)) {
            return false;
        }
        if (!makeOwnerWritable(dst)) {
            return false;
        }
    }
    return true;
}

bool writeTextFile(const QString& path, const QByteArray& bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const bool ok = file.write(bytes) == bytes.size();
    file.close();
    return ok;
}

QByteArray alphaNotesJson()
{
    return QByteArray(R"json({
        "releases": [
            {
                "version": "1.3.0",
                "date": "2026-04-10",
                "highlights": ["New: Unreleased feature clamped by module Version (#99)"]
            },
            {
                "version": "1.2.0",
                "date": "2026-03-15",
                "highlights": ["New: Alpha feature (#12)"]
            },
            {
                "version": "1.0.0",
                "date": "2026-02-01",
                "highlights": ["New: Shared date and version entry"]
            }
        ]
    })json");
}

QByteArray betaNotesJson()
{
    return QByteArray(R"json({
        "releases": [
            {
                "version": "2.0.0",
                "date": "2026-03-15",
                "highlights": ["Changed: Same date as Alpha 1.2.0 but higher version (#7)"]
            },
            {
                "version": "1.0.0",
                "date": "2026-02-01",
                "highlights": ["Fixed: Same date and version as Alpha 1.0.0 (#8)"]
            }
        ]
    })json");
}

} // namespace

class TestModuleReleaseNotes : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        PhosphorControlTest::sweepDeadStaging(
            QRegularExpression(QStringLiteral("^test_module_release_notes-.*-(\\d+)-[^/]+$")));
    }

    void aggregatesWithoutLoadingModulesAndSortsDeterministically()
    {
        QTemporaryDir pluginsDir(stagingTemplate(QStringLiteral("agg")));
        QTemporaryDir dataDir;
        QTemporaryDir stateDir;
        QVERIFY(pluginsDir.isValid());
        QVERIFY(dataDir.isValid());
        QVERIFY(stateDir.isValid());

        // rnalpha uses MODE 44 (unloadable library), proving loadModule() is never called.
        QVERIFY(stageFixtures(pluginsDir.path(),
                              {QStringLiteral("rnalpha"), QStringLiteral("rnbeta"), QStringLiteral("rnplain")}));
        QVERIFY(writeTextFile(dataDir.filePath(QStringLiteral("phosphor-works/alpha-app/whatsnew.json")),
                              alphaNotesJson()));
        QVERIFY(writeTextFile(dataDir.filePath(QStringLiteral("custom/beta-notes.json")), betaNotesJson()));

        // Seed alpha-app as upgraded from 1.0.0. Leave beta-app unseeded (fresh install).
        QVERIFY(writeTextFile(stateDir.filePath(QStringLiteral("phosphor-works/alpha-app/whatsnew.json")),
                              QByteArrayLiteral(R"({"lastSeenVersion":"1.0.0","lastNotifiedVersion":"1.0.0"})")));

        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setSentinelPath(QString());
        host.setSearchPaths({{pluginsDir.path(), PhosphorRegistry::PluginOrigin::Development}});
        host.start();

        ModuleReleaseNotes notes(&host, {dataDir.path()}, stateDir.path());

        // None of the modules were loaded.
        QCOMPARE(host.state(QStringLiteral("rnalpha")), State::Available);
        QCOMPARE(host.state(QStringLiteral("rnbeta")), State::Available);
        QCOMPARE(host.state(QStringLiteral("rnplain")), State::Available);

        QVERIFY(!notes.failed());
        QCOMPARE(notes.unseenAppCount(), 1);
        QVERIFY(notes.isModuleUnseen(QStringLiteral("rnalpha")));
        QVERIFY(!notes.isModuleUnseen(QStringLiteral("rnbeta")));
        QVERIFY(!notes.isModuleUnseen(QStringLiteral("rnplain")));
        QVERIFY(!notes.isModuleUnseen(QStringLiteral("no-such-module")));

        // Verify clamping (Alpha 1.3.0 omitted) and sort order:
        // 1. 2026-03-15 Beta App 2.0.0 (date tie -> higher version)
        // 2. 2026-03-15 Alpha App 1.2.0 (unseen == true)
        // 3. 2026-02-01 Alpha App 1.0.0 (date + version tie -> name asc)
        // 4. 2026-02-01 Beta App 1.0.0
        const QVariantList list = notes.releases();
        QCOMPARE(list.size(), 4);

        QCOMPARE(list.at(0).toMap().value(QStringLiteral("name")).toString(), QStringLiteral("Beta App"));
        QCOMPARE(list.at(0).toMap().value(QStringLiteral("version")).toString(), QStringLiteral("2.0.0"));
        QCOMPARE(list.at(0).toMap().value(QStringLiteral("unseen")).toBool(), false);

        QCOMPARE(list.at(1).toMap().value(QStringLiteral("name")).toString(), QStringLiteral("Alpha App"));
        QCOMPARE(list.at(1).toMap().value(QStringLiteral("version")).toString(), QStringLiteral("1.2.0"));
        QCOMPARE(list.at(1).toMap().value(QStringLiteral("unseen")).toBool(), true);

        QCOMPARE(list.at(2).toMap().value(QStringLiteral("name")).toString(), QStringLiteral("Alpha App"));
        QCOMPARE(list.at(2).toMap().value(QStringLiteral("version")).toString(), QStringLiteral("1.0.0"));
        QCOMPARE(list.at(2).toMap().value(QStringLiteral("unseen")).toBool(), false);

        QCOMPARE(list.at(3).toMap().value(QStringLiteral("name")).toString(), QStringLiteral("Beta App"));
        QCOMPARE(list.at(3).toMap().value(QStringLiteral("version")).toString(), QStringLiteral("1.0.0"));
        QCOMPARE(list.at(3).toMap().value(QStringLiteral("unseen")).toBool(), false);
    }

    void releasesNameTheAppOfAModuleWithAnotherName()
    {
        QTemporaryDir pluginsDir(stagingTemplate(QStringLiteral("named")));
        QTemporaryDir dataDir;
        QTemporaryDir stateDir;
        QVERIFY(pluginsDir.isValid());
        QVERIFY(dataDir.isValid());
        QVERIFY(stateDir.isValid());
        QVERIFY(stageFixtures(pluginsDir.path(), {QStringLiteral("appnamed")}));
        QVERIFY(writeTextFile(
            dataDir.filePath(QStringLiteral("phosphor-works/named-app/whatsnew.json")),
            QByteArrayLiteral(
                R"({"releases":[{"version":"1.0.0","date":"2026-06-01","highlights":["New: A feature"]}]})")));

        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setSentinelPath(QString());
        host.setSearchPaths({{pluginsDir.path(), PhosphorRegistry::PluginOrigin::Development}});
        host.start();

        ModuleReleaseNotes notes(&host, {dataDir.path()}, stateDir.path());
        const QVariantList list = notes.releases();
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.at(0).toMap().value(QStringLiteral("name")).toString(), QStringLiteral("Aardvark App"));
    }

    void markAllSeenWritesPerAppStateAndRefreshSyncsDisk()
    {
        QTemporaryDir pluginsDir(stagingTemplate(QStringLiteral("seen")));
        QTemporaryDir dataDir;
        QTemporaryDir stateDir;
        QVERIFY(pluginsDir.isValid());
        QVERIFY(dataDir.isValid());
        QVERIFY(stateDir.isValid());

        QVERIFY(stageFixtures(pluginsDir.path(), {QStringLiteral("rnalpha"), QStringLiteral("rnbeta")}));
        const QString alphaNotesPath = dataDir.filePath(QStringLiteral("phosphor-works/alpha-app/whatsnew.json"));
        QVERIFY(writeTextFile(alphaNotesPath, alphaNotesJson()));
        QVERIFY(writeTextFile(dataDir.filePath(QStringLiteral("custom/beta-notes.json")), betaNotesJson()));

        const QString alphaStatePath = stateDir.filePath(QStringLiteral("phosphor-works/alpha-app/whatsnew.json"));
        const QString betaStatePath = stateDir.filePath(QStringLiteral("phosphor-works/beta-app/whatsnew.json"));
        QVERIFY(writeTextFile(alphaStatePath,
                              QByteArrayLiteral(R"({"lastSeenVersion":"1.0.0","lastNotifiedVersion":"1.0.0"})")));
        QVERIFY(writeTextFile(betaStatePath,
                              QByteArrayLiteral(R"({"lastSeenVersion":"1.0.0","lastNotifiedVersion":"1.0.0"})")));

        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setSentinelPath(QString());
        host.setSearchPaths({{pluginsDir.path(), PhosphorRegistry::PluginOrigin::Development}});
        host.start();

        ModuleReleaseNotes notes(&host, {dataDir.path()}, stateDir.path());
        QCOMPARE(notes.unseenAppCount(), 2);

        QSignalSpy unseenSpy(&notes, &ModuleReleaseNotes::unseenChanged);
        QSignalSpy releasesSpy(&notes, &ModuleReleaseNotes::releasesChanged);

        notes.markAllSeen();
        QCOMPARE(unseenSpy.count(), 1);
        QCOMPARE(releasesSpy.count(), 1);
        QCOMPARE(notes.unseenAppCount(), 0);
        QVERIFY(!notes.isModuleUnseen(QStringLiteral("rnalpha")));
        QVERIFY(!notes.isModuleUnseen(QStringLiteral("rnbeta")));

        // Verify per-app shared state files were updated.
        QFile alphaState(alphaStatePath);
        QVERIFY(alphaState.open(QIODevice::ReadOnly));
        const QJsonObject alphaObj = QJsonDocument::fromJson(alphaState.readAll()).object();
        QCOMPARE(alphaObj.value(QLatin1String("lastSeenVersion")).toString(), QStringLiteral("1.2.0"));
        QCOMPARE(alphaObj.value(QLatin1String("lastNotifiedVersion")).toString(), QStringLiteral("1.2.0"));

        QFile betaState(betaStatePath);
        QVERIFY(betaState.open(QIODevice::ReadOnly));
        const QJsonObject betaObj = QJsonDocument::fromJson(betaState.readAll()).object();
        QCOMPARE(betaObj.value(QLatin1String("lastSeenVersion")).toString(), QStringLiteral("2.0.0"));

        // Second markAllSeen() is a no-op with no signals.
        notes.markAllSeen();
        QCOMPARE(unseenSpy.count(), 1);
        QCOMPARE(releasesSpy.count(), 1);

        // Unchanged refresh emits nothing.
        notes.refresh();
        QCOMPARE(unseenSpy.count(), 1);
        QCOMPARE(releasesSpy.count(), 1);

        // Simulate external downgrade of alpha state, then external app marking seen via ReleaseNotesStore.
        QVERIFY(writeTextFile(alphaStatePath,
                              QByteArrayLiteral(R"({"lastSeenVersion":"1.0.0","lastNotifiedVersion":"1.0.0"})")));
        notes.refresh();
        QCOMPARE(unseenSpy.count(), 2);
        QCOMPARE(notes.unseenAppCount(), 1);
        QVERIFY(notes.isModuleUnseen(QStringLiteral("rnalpha")));

        PhosphorFsLoader::ReleaseNotesStore standaloneApp({
            .stateFilePath = alphaStatePath,
            .releaseFilePath = alphaNotesPath,
            .appVersion = QStringLiteral("1.2.0"),
        });
        standaloneApp.markSeen();
        notes.refresh();
        QCOMPARE(unseenSpy.count(), 3);
        QCOMPARE(notes.unseenAppCount(), 0);
        QVERIFY(!notes.isModuleUnseen(QStringLiteral("rnalpha")));
    }

    void failedFlagDistinguishesNoDeclaredPartialAndAllFailed()
    {
        QTemporaryDir dataDir;
        QTemporaryDir stateDir;
        QVERIFY(dataDir.isValid());
        QVERIFY(stateDir.isValid());
        QVERIFY(writeTextFile(dataDir.filePath(QStringLiteral("phosphor-works/alpha-app/whatsnew.json")),
                              alphaNotesJson()));

        // No modules declare release notes -> not failed.
        {
            QTemporaryDir pluginsDir(stagingTemplate(QStringLiteral("none")));
            QVERIFY(pluginsDir.isValid());
            QVERIFY(stageFixtures(pluginsDir.path(), {QStringLiteral("rnplain")}));
            ApplicationController app;
            ModuleHost host(&app);
            host.setLiveReload(false);
            host.setSentinelPath(QString());
            host.setSearchPaths({{pluginsDir.path(), PhosphorRegistry::PluginOrigin::Development}});
            host.start();

            ModuleReleaseNotes notes(&host, {dataDir.path()}, stateDir.path());
            QVERIFY(!notes.failed());
            QVERIFY(notes.releases().isEmpty());
        }

        // One module loads and one fails -> not failed.
        {
            QTemporaryDir pluginsDir(stagingTemplate(QStringLiteral("partial")));
            QVERIFY(pluginsDir.isValid());
            QVERIFY(stageFixtures(pluginsDir.path(), {QStringLiteral("rnalpha"), QStringLiteral("rngamma")}));
            ApplicationController app;
            ModuleHost host(&app);
            host.setLiveReload(false);
            host.setSentinelPath(QString());
            host.setSearchPaths({{pluginsDir.path(), PhosphorRegistry::PluginOrigin::Development}});
            host.start();

            ModuleReleaseNotes notes(&host, {dataDir.path()}, stateDir.path());
            QVERIFY(!notes.failed());
            QCOMPARE(notes.releases().size(), 2);
        }

        // All declared modules fail -> failed == true.
        {
            QTemporaryDir pluginsDir(stagingTemplate(QStringLiteral("allfail")));
            QVERIFY(pluginsDir.isValid());
            QVERIFY(stageFixtures(pluginsDir.path(), {QStringLiteral("rngamma")}));
            ApplicationController app;
            ModuleHost host(&app);
            host.setLiveReload(false);
            host.setSentinelPath(QString());
            host.setSearchPaths({{pluginsDir.path(), PhosphorRegistry::PluginOrigin::Development}});
            host.start();

            ModuleReleaseNotes notes(&host, {dataDir.path()}, stateDir.path());
            QVERIFY(notes.failed());
            QVERIFY(notes.releases().isEmpty());
        }
    }

    void issueUrlValidatesDigitsAndHttps()
    {
        QTemporaryDir pluginsDir(stagingTemplate(QStringLiteral("issues")));
        QTemporaryDir dataDir;
        QTemporaryDir stateDir;
        QVERIFY(pluginsDir.isValid());
        QVERIFY(dataDir.isValid());
        QVERIFY(stateDir.isValid());

        QVERIFY(stageFixtures(pluginsDir.path(),
                              {QStringLiteral("rnalpha"), QStringLiteral("rnbeta"), QStringLiteral("rngamma")}));
        QVERIFY(writeTextFile(dataDir.filePath(QStringLiteral("phosphor-works/alpha-app/whatsnew.json")),
                              alphaNotesJson()));
        QVERIFY(writeTextFile(dataDir.filePath(QStringLiteral("custom/beta-notes.json")), betaNotesJson()));

        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setSentinelPath(QString());
        host.setSearchPaths({{pluginsDir.path(), PhosphorRegistry::PluginOrigin::Development}});
        host.start();

        ModuleReleaseNotes notes(&host, {dataDir.path()}, stateDir.path());

        QCOMPARE(notes.issueUrl(QStringLiteral("123"), QStringLiteral("Alpha App")),
                 QUrl(QStringLiteral("https://example.org/org/alpha/issues/123")));
        QCOMPARE(notes.issueUrl(QStringLiteral("#456"), QStringLiteral("Alpha App")),
                 QUrl(QStringLiteral("https://example.org/org/alpha/issues/456")));
        // Trailing slash does not double-slash and percent-encoding is preserved without double-encoding.
        const QUrl betaUrl = notes.issueUrl(QStringLiteral("78"), QStringLiteral("Beta App"));
        QCOMPARE(betaUrl.toString(QUrl::FullyEncoded), QStringLiteral("https://example.org/org%20name/beta/issues/78"));

        const QStringList badNumbers{
            QString(),
            QStringLiteral("#"),
            QStringLiteral("##123"),
            QStringLiteral("123/../../evil"),
            QStringLiteral("123?foo=bar"),
            QStringLiteral("123#frag"),
            QStringLiteral("abc"),
            QStringLiteral(" 123"),
            QStringLiteral("123 "),
            QStringLiteral("12\n3"),
            QString::fromUtf8("\xd9\xa1\xd9\xa2\xd9\xa3"), // Arabic-Indic digits
        };
        for (const QString& bad : badNumbers) {
            QVERIFY2(!notes.issueUrl(bad, QStringLiteral("Alpha App")).isValid(), qPrintable(bad));
        }

        // Unknown app, empty app, or module with no IssuesUrl.
        QVERIFY(!notes.issueUrl(QStringLiteral("42"), QString()).isValid());
        QVERIFY(!notes.issueUrl(QStringLiteral("42"), QStringLiteral("Unknown App")).isValid());
        QVERIFY(!notes.issueUrl(QStringLiteral("42"), QStringLiteral("Gamma App")).isValid());
    }

    void constructedBeforeHostStartPopulatesOnStart()
    {
        QTemporaryDir pluginsDir(stagingTemplate(QStringLiteral("prestart")));
        QTemporaryDir dataDir;
        QTemporaryDir stateDir;
        QVERIFY(pluginsDir.isValid());
        QVERIFY(dataDir.isValid());
        QVERIFY(stateDir.isValid());

        QVERIFY(stageFixtures(pluginsDir.path(), {QStringLiteral("rnalpha")}));
        QVERIFY(writeTextFile(dataDir.filePath(QStringLiteral("phosphor-works/alpha-app/whatsnew.json")),
                              alphaNotesJson()));
        QVERIFY(writeTextFile(stateDir.filePath(QStringLiteral("phosphor-works/alpha-app/whatsnew.json")),
                              QByteArrayLiteral(R"({"lastSeenVersion":"1.0.0","lastNotifiedVersion":"1.0.0"})")));

        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setSentinelPath(QString());
        host.setSearchPaths({{pluginsDir.path(), PhosphorRegistry::PluginOrigin::Development}});

        ModuleReleaseNotes notes(&host, {dataDir.path()}, stateDir.path());
        QVERIFY(notes.releases().isEmpty());
        QCOMPARE(notes.unseenAppCount(), 0);
        QVERIFY(!notes.failed());

        QSignalSpy releasesSpy(&notes, &ModuleReleaseNotes::releasesChanged);
        QSignalSpy unseenSpy(&notes, &ModuleReleaseNotes::unseenChanged);
        host.start();

        QVERIFY(releasesSpy.count() >= 1);
        QCOMPARE(unseenSpy.count(), 1);
        QCOMPARE(notes.releases().size(), 2);
        QCOMPARE(notes.unseenAppCount(), 1);
        QVERIFY(notes.isModuleUnseen(QStringLiteral("rnalpha")));
        QCOMPARE(host.state(QStringLiteral("rnalpha")), State::Available);
    }

    void recoversFailedModuleOnRefresh()
    {
        QTemporaryDir pluginsDir(stagingTemplate(QStringLiteral("recover")));
        QTemporaryDir dataDir;
        QTemporaryDir stateDir;
        QVERIFY(pluginsDir.isValid());
        QVERIFY(dataDir.isValid());
        QVERIFY(stateDir.isValid());

        QVERIFY(stageFixtures(pluginsDir.path(), {QStringLiteral("rnalpha")}));
        const QString alphaPath = dataDir.filePath(QStringLiteral("phosphor-works/alpha-app/whatsnew.json"));
        QVERIFY(writeTextFile(alphaPath, QByteArrayLiteral("{corrupt json")));

        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setSentinelPath(QString());
        host.setSearchPaths({{pluginsDir.path(), PhosphorRegistry::PluginOrigin::Development}});
        host.start();

        ModuleReleaseNotes notes(&host, {dataDir.path()}, stateDir.path());
        QVERIFY(notes.failed());
        QVERIFY(notes.releases().isEmpty());

        // Fix the file on disk and refresh.
        QVERIFY(writeTextFile(alphaPath, alphaNotesJson()));
        QSignalSpy releasesSpy(&notes, &ModuleReleaseNotes::releasesChanged);
        notes.refresh();

        QCOMPARE(releasesSpy.count(), 1);
        QVERIFY(!notes.failed());
        QCOMPARE(notes.releases().size(), 2);
    }

    void handlesHostDestroyedAndNullHost()
    {
        // Null host is safe.
        {
            ModuleReleaseNotes nullNotes(nullptr);
            QVERIFY(!nullNotes.failed());
            QVERIFY(nullNotes.releases().isEmpty());
            QCOMPARE(nullNotes.unseenAppCount(), 0);
            QVERIFY(!nullNotes.isModuleUnseen(QStringLiteral("rnalpha")));
            QVERIFY(!nullNotes.issueUrl(QStringLiteral("1"), QStringLiteral("Alpha App")).isValid());
            nullNotes.markAllSeen();
            nullNotes.refresh();
        }

        // Destroying ModuleHost while ModuleReleaseNotes is alive clears state cleanly.
        QTemporaryDir pluginsDir(stagingTemplate(QStringLiteral("destroyed")));
        QTemporaryDir dataDir;
        QTemporaryDir stateDir;
        QVERIFY(pluginsDir.isValid());
        QVERIFY(dataDir.isValid());
        QVERIFY(stateDir.isValid());

        QVERIFY(stageFixtures(pluginsDir.path(), {QStringLiteral("rnalpha")}));
        QVERIFY(writeTextFile(dataDir.filePath(QStringLiteral("phosphor-works/alpha-app/whatsnew.json")),
                              alphaNotesJson()));
        QVERIFY(writeTextFile(stateDir.filePath(QStringLiteral("phosphor-works/alpha-app/whatsnew.json")),
                              QByteArrayLiteral(R"({"lastSeenVersion":"1.0.0","lastNotifiedVersion":"1.0.0"})")));

        ApplicationController app;
        auto host = std::make_unique<ModuleHost>(&app);
        host->setLiveReload(false);
        host->setSentinelPath(QString());
        host->setSearchPaths({{pluginsDir.path(), PhosphorRegistry::PluginOrigin::Development}});
        host->start();

        ModuleReleaseNotes notes(host.get(), {dataDir.path()}, stateDir.path());
        QCOMPARE(notes.releases().size(), 2);
        QCOMPARE(notes.unseenAppCount(), 1);

        QSignalSpy releasesSpy(&notes, &ModuleReleaseNotes::releasesChanged);
        QSignalSpy unseenSpy(&notes, &ModuleReleaseNotes::unseenChanged);
        host.reset();

        QCOMPARE(releasesSpy.count(), 1);
        QCOMPARE(unseenSpy.count(), 1);
        QVERIFY(notes.releases().isEmpty());
        QCOMPARE(notes.unseenAppCount(), 0);
        QVERIFY(!notes.failed());
    }

    void aggregatesRuntimeRegisteredReleaseNotesAndPrepareForOpen()
    {
        QTemporaryDir pluginsDir(stagingTemplate(QStringLiteral("runtime")));
        QTemporaryDir dataDir;
        QTemporaryDir stateDir;
        QVERIFY(pluginsDir.isValid());
        QVERIFY(dataDir.isValid());
        QVERIFY(stateDir.isValid());

        QVERIFY(stageFixtures(pluginsDir.path(), {QStringLiteral("runtimenotes")}));
        const QString notesPath = dataDir.filePath(QStringLiteral("runtime-whatsnew.json"));
        const QString statePath = stateDir.filePath(QStringLiteral("runtime-state.json"));
        QVERIFY(writeTextFile(notesPath, alphaNotesJson()));
        QVERIFY(writeTextFile(statePath,
                              QByteArrayLiteral(R"({"lastSeenVersion":"1.0.0","lastNotifiedVersion":"1.0.0"})")));

        qputenv("FAKE_RELEASE_NOTES_PATH", notesPath.toUtf8());
        qputenv("FAKE_RELEASE_STATE_PATH", statePath.toUtf8());
        qputenv("FAKE_RELEASE_VERSION", "1.2.0");
        qputenv("FAKE_RELEASE_ISSUES_URL", "https://example.org/org/runtime/issues");
        const auto clearEnv = qScopeGuard([] {
            qunsetenv("FAKE_RELEASE_NOTES_PATH");
            qunsetenv("FAKE_RELEASE_STATE_PATH");
            qunsetenv("FAKE_RELEASE_VERSION");
            qunsetenv("FAKE_RELEASE_ISSUES_URL");
        });

        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setSentinelPath(QString());
        host.setSearchPaths({{pluginsDir.path(), PhosphorRegistry::PluginOrigin::Development}});
        host.start();

        ModuleReleaseNotes notes(&host, {dataDir.path()}, stateDir.path());
        QVERIFY(notes.releases().isEmpty());
        QVERIFY(!notes.hasUnseen());

        QSignalSpy releasesSpy(&notes, &ModuleReleaseNotes::releasesChanged);
        QSignalSpy unseenSpy(&notes, &ModuleReleaseNotes::unseenChanged);
        QVERIFY(host.loadModule(QStringLiteral("runtimenotes")));

        QVERIFY(releasesSpy.count() >= 1);
        QVERIFY(unseenSpy.count() >= 1);
        QVERIFY(notes.hasUnseen());
        QCOMPARE(notes.unseenAppCount(), 1);
        QCOMPARE(notes.releases().size(), 2);
        QCOMPARE(notes.issueUrl(QStringLiteral("#42"), QStringLiteral("Runtime Notes")),
                 QUrl(QStringLiteral("https://example.org/org/runtime/issues/42")));

        // prepareForOpen() preserves unseen flags inside the open dialog snapshot
        // while clearing unseenAppCount and hasUnseen in one signal.
        unseenSpy.clear();
        notes.prepareForOpen();
        QCOMPARE(unseenSpy.count(), 1);
        QVERIFY(!notes.hasUnseen());
        QCOMPARE(notes.unseenAppCount(), 0);
        QCOMPARE(notes.releases().size(), 2);
        QCOMPARE(notes.releases().at(0).toMap().value(QStringLiteral("unseen")).toBool(), true);
        // Calling prepareForOpen() again emits no redundant unseenChanged().
        notes.prepareForOpen();
        QCOMPARE(unseenSpy.count(), 1);
        // A later refresh reads the persisted seen state and clears the snapshot flag too.
        notes.refresh();
        QCOMPARE(notes.releases().size(), 2);
        QCOMPARE(notes.releases().at(0).toMap().value(QStringLiteral("unseen")).toBool(), false);
    }

    void loadsRuntimeReleaseNotesFromQrcUrl()
    {
        QTemporaryDir pluginsDir(stagingTemplate(QStringLiteral("runtime-qrc")));
        QTemporaryDir stateDir;
        QVERIFY(pluginsDir.isValid());
        QVERIFY(stateDir.isValid());

        QVERIFY(stageFixtures(pluginsDir.path(), {QStringLiteral("runtimenotes")}));
        const QString statePath = stateDir.filePath(QStringLiteral("qrc-state.json"));

        qputenv("FAKE_RELEASE_NOTES_PATH", "qrc:/test-notes/whatsnew.json");
        qputenv("FAKE_RELEASE_STATE_PATH", statePath.toUtf8());
        qputenv("FAKE_RELEASE_VERSION", "1.2.0");
        const auto clearEnv = qScopeGuard([] {
            qunsetenv("FAKE_RELEASE_NOTES_PATH");
            qunsetenv("FAKE_RELEASE_STATE_PATH");
            qunsetenv("FAKE_RELEASE_VERSION");
        });

        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setSentinelPath(QString());
        host.setSearchPaths({{pluginsDir.path(), PhosphorRegistry::PluginOrigin::Development}});
        host.start();

        ModuleReleaseNotes notes(&host, {}, stateDir.path());
        QVERIFY(host.loadModule(QStringLiteral("runtimenotes")));
        QVERIFY(!notes.failed());
        QCOMPARE(notes.releases().size(), 1);
        QCOMPARE(notes.releases().at(0).toMap().value(QStringLiteral("version")).toString(), QStringLiteral("1.2.0"));
        QCOMPARE(notes.releases().at(0).toMap().value(QStringLiteral("highlights")).toStringList(),
                 QStringList{QStringLiteral("New: Loaded from qrc")});
    }
};

QTEST_MAIN(TestModuleReleaseNotes)
#include "test_module_release_notes.moc"
