// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "module_fixtures.h"

#include <PhosphorControl/ApplicationController.h>
#include <PhosphorControl/ConfigFileEntry.h>
#include <PhosphorControl/ModuleHost.h>
#include <PhosphorControl/PageRegistry.h>
#include <PhosphorControl/ShortcutTableModel.h>

#include <PhosphorRegistry/PluginCatalog.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QMetaObject>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

#include <optional>

using PhosphorControl::ApplicationController;
using PhosphorControl::ConfigFileEntry;
using PhosphorControl::ModuleHost;
using PhosphorControl::ShortcutTableModel;
using PhosphorRegistry::PluginSearchPath;

namespace {

class StagingHarness
{
public:
    StagingHarness()
        : m_dir(QStringLiteral(PHOSPHOR_CONTROL_STAGING_DIR)
                + QStringLiteral("/shellapi-%1-XXXXXX").arg(QCoreApplication::applicationPid()))
    {
        QDir(m_dir.path()).mkpath(QStringLiteral("control"));
    }

    QString dirPath() const
    {
        return m_dir.path();
    }

    QString stage(const QString& variant, const QString& fileName = QString()) const
    {
        const QString src = PhosphorControlTest::fixturePath(variant);
        const QString dst = m_dir.path() + QStringLiteral("/control/")
            + (fileName.isEmpty() ? (variant + QStringLiteral(".so")) : fileName);
        QFile::remove(dst);
        if (!QFile::copy(src, dst)) {
            return {};
        }
        return dst;
    }

    QList<PluginSearchPath> searchPaths() const
    {
        return {
            PluginSearchPath{m_dir.path() + QStringLiteral("/control"), PhosphorRegistry::PluginOrigin::Development}};
    }

    QString sentinelPath() const
    {
        return m_dir.path() + QStringLiteral("/sentinel");
    }

private:
    QTemporaryDir m_dir;
};

QVariantMap findSummary(const QVariantList& list, const QString& id)
{
    for (const QVariant& v : list) {
        const QVariantMap map = v.toMap();
        if (map.value(QStringLiteral("id")).toString() == id) {
            return map;
        }
    }
    return {};
}

} // namespace

class TestModuleHostShellApi : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        PhosphorControlTest::sweepDeadStaging(QRegularExpression(QStringLiteral("^shellapi-(\\d+)-")));
    }

    void configurablePlaceholderPageSourceAppliesToModuleAndRefusedPages()
    {
        StagingHarness stage;
        QVERIFY(!stage.stage(QStringLiteral("shell_a")).isEmpty());
        QVERIFY(!stage.stage(QStringLiteral("wrongapi")).isEmpty());

        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setSearchPaths(stage.searchPaths());
        host.setSentinelPath(stage.sentinelPath());

        // Default matches static placeholderPageSource().
        QCOMPARE(host.placeholderPageUrl(), ModuleHost::placeholderPageSource());

        QSignalSpy urlSpy(&host, &ModuleHost::placeholderPageUrlChanged);
        // Relative URL is rejected.
        host.setPlaceholderPageSource(QUrl(QStringLiteral("ModulePage.qml")));
        QCOMPARE(host.placeholderPageUrl(), ModuleHost::placeholderPageSource());
        QCOMPARE(urlSpy.size(), 0);

        const QUrl customUrl(QStringLiteral("qrc:/qt/qml/example/shell/ModulePage.qml"));
        host.setPlaceholderPageSource(customUrl);
        QCOMPARE(host.placeholderPageUrl(), customUrl);
        QCOMPARE(urlSpy.size(), 1);

        // Setting the same URL emits nothing.
        host.setPlaceholderPageSource(customUrl);
        QCOMPARE(urlSpy.size(), 1);

        // Empty restores default, then set custom again before start().
        host.setPlaceholderPageSource(QUrl());
        QCOMPARE(host.placeholderPageUrl(), ModuleHost::placeholderPageSource());
        QCOMPARE(urlSpy.size(), 2);

        host.setPlaceholderPageSource(customUrl);
        QCOMPARE(host.placeholderPageUrl(), customUrl);
        QCOMPARE(urlSpy.size(), 3);

        host.start();

        // Both normal module placeholders and refused diagnostic pages use customUrl.
        QCOMPARE(app.registry()->entry(QStringLiteral("shell_a:general")).qmlSource, customUrl);
        QCOMPARE(app.registry()->entry(ModuleHost::refusedPageId(QStringLiteral("wrongapi"))).qmlSource, customUrl);

        // Changing placeholder URL after start() is ignored.
        host.setPlaceholderPageSource(QUrl(QStringLiteral("qrc:/other/Page.qml")));
        QCOMPARE(host.placeholderPageUrl(), customUrl);
        QCOMPARE(urlSpy.size(), 3);
    }

    void moduleSummariesCoverAllStatesAndInvokableRetryWorks()
    {
        StagingHarness stage;
        QVERIFY(!stage.stage(QStringLiteral("shell_a")).isEmpty());
        QVERIFY(!stage.stage(QStringLiteral("good")).isEmpty());
        QVERIFY(!stage.stage(QStringLiteral("badmetadata")).isEmpty());
        QVERIFY(!stage.stage(QStringLiteral("wrongapi")).isEmpty());

        // Pre-seed the crash sentinel with "good" so it starts DisabledAfterCrash ("stopped").
        {
            QFile sentinel(stage.sentinelPath());
            QVERIFY(sentinel.open(QIODevice::WriteOnly | QIODevice::Truncate));
            sentinel.write("{\"disabled\":[\"good\"]}\n");
        }

        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setSearchPaths(stage.searchPaths());
        host.setSentinelPath(stage.sentinelPath());
        host.setPrimaryModule(QStringLiteral("shell_a"));

        QSignalSpy summarySpy(&host, &ModuleHost::moduleSummariesChanged);
        host.start();
        QVERIFY(summarySpy.size() >= 1);

        const QVariantList initial = host.moduleSummaries();
        QCOMPARE(initial.size(), 4);
        // Primary module comes first.
        QCOMPARE(initial.at(0).toMap().value(QStringLiteral("id")).toString(), QStringLiteral("shell_a"));

        const QVariantMap shellA = findSummary(initial, QStringLiteral("shell_a"));
        QCOMPARE(shellA.value(QStringLiteral("name")).toString(), QStringLiteral("Shell A"));
        QCOMPARE(shellA.value(QStringLiteral("version")).toString(), QStringLiteral("1.2.3"));
        QCOMPARE(shellA.value(QStringLiteral("state")).toString(), QStringLiteral("available"));
        QVERIFY(shellA.value(QStringLiteral("reason")).toString().isEmpty());
        QVERIFY(!shellA.value(QStringLiteral("canRetry")).toBool());

        const QVariantMap stopped = findSummary(initial, QStringLiteral("good"));
        QCOMPARE(stopped.value(QStringLiteral("state")).toString(), QStringLiteral("stopped"));
        QVERIFY(!stopped.value(QStringLiteral("reason")).toString().isEmpty());
        QVERIFY(stopped.value(QStringLiteral("canRetry")).toBool());

        const QVariantMap failed = findSummary(initial, QStringLiteral("badmetadata"));
        QCOMPARE(failed.value(QStringLiteral("state")).toString(), QStringLiteral("failed"));
        QVERIFY(!failed.value(QStringLiteral("reason")).toString().isEmpty());
        QVERIFY(!failed.value(QStringLiteral("canRetry")).toBool());

        const QVariantMap refused = findSummary(initial, QStringLiteral("wrongapi"));
        QCOMPARE(refused.value(QStringLiteral("state")).toString(), QStringLiteral("refused"));
        QVERIFY(!refused.value(QStringLiteral("reason")).toString().isEmpty());
        QVERIFY(!refused.value(QStringLiteral("canRetry")).toBool());

        // Invoke 1-argument Q_INVOKABLE retryModule(QString) through QMetaObject (as QML does).
        const int beforeRetryCount = summarySpy.size();
        bool retried = false;
        QVERIFY(QMetaObject::invokeMethod(&host, "retryModule", Qt::DirectConnection, Q_RETURN_ARG(bool, retried),
                                          Q_ARG(QString, QStringLiteral("good"))));
        QVERIFY(retried);
        QVERIFY(summarySpy.size() > beforeRetryCount);

        const QVariantMap loaded = findSummary(host.moduleSummaries(), QStringLiteral("good"));
        QCOMPARE(loaded.value(QStringLiteral("state")).toString(), QStringLiteral("loaded"));
        QVERIFY(loaded.value(QStringLiteral("reason")).toString().isEmpty());
        QVERIFY(!loaded.value(QStringLiteral("canRetry")).toBool());
    }

    void moduleSummariesNameTheApp()
    {
        StagingHarness stage;
        for (const QString& variant : {QStringLiteral("rnplain"), QStringLiteral("appnamed"),
                                       QStringLiteral("appnamedrefused"), QStringLiteral("appblankrefused")}) {
            QVERIFY(!stage.stage(variant).isEmpty());
        }
        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setLocale(QLocale::c());
        host.setSearchPaths(stage.searchPaths());
        host.setSentinelPath(stage.sentinelPath());
        host.start();

        const QVariantList summaries = host.moduleSummaries();
        QCOMPARE(findSummary(summaries, QStringLiteral("appnamed")).value(QStringLiteral("name")).toString(),
                 QStringLiteral("Aardvark App"));
        QCOMPARE(findSummary(summaries, QStringLiteral("appnamedrefused")).value(QStringLiteral("name")).toString(),
                 QStringLiteral("Old App"));
        QCOMPARE(findSummary(summaries, QStringLiteral("appblankrefused")).value(QStringLiteral("name")).toString(),
                 QStringLiteral("Plain Name"));
        // Modules with the same order sort by the names that show: "Aardvark App", then "Plain Module".
        QStringList ids;
        for (const QVariant& summary : summaries) {
            ids.append(summary.toMap().value(QStringLiteral("id")).toString());
        }
        QCOMPARE(ids,
                 (QStringList{QStringLiteral("appnamed"), QStringLiteral("rnplain"), QStringLiteral("appblankrefused"),
                              QStringLiteral("appnamedrefused")}));

        // The sidebar keeps the name of the module.
        QCOMPARE(app.registry()->entry(QStringLiteral("appnamed")).title, QStringLiteral("Zebra"));
        QCOMPARE(app.registry()->entry(ModuleHost::refusedPageId(QStringLiteral("appnamedrefused"))).title,
                 QStringLiteral("Old Name"));
    }

    void aggregatesShortcutTableAndConfigFilesAcrossPrepareAndLoad()
    {
        const auto cleanup = qScopeGuard([]() {
            qApp->setProperty("fakeShortcutSeq_shell_a", QVariant());
            qApp->setProperty("fakeShortcutSeq_shell_b", QVariant());
            qApp->setProperty("fakeConfigError_shell_a", QVariant());
            qApp->setProperty("fakeConfigErrorOnLoad_shell_b", QVariant());
        });
        qApp->setProperty("fakeShortcutSeq_shell_a", QStringLiteral("Alt+Meta+["));
        qApp->setProperty("fakeShortcutSeq_shell_b", QStringLiteral("Meta+Alt+["));
        qApp->setProperty("fakeConfigError_shell_a", QStringLiteral("Line 2: invalid JSON"));
        qApp->setProperty("fakeConfigErrorOnLoad_shell_b", QStringLiteral("Read-only directory"));

        StagingHarness stage;
        QVERIFY(!stage.stage(QStringLiteral("shell_a")).isEmpty());
        QVERIFY(!stage.stage(QStringLiteral("shell_b")).isEmpty());

        ApplicationController app;
        QSignalSpy appConfigSpy(&app, &ApplicationController::configFilesChanged);
        {
            ModuleHost host(&app);
            host.setLiveReload(false);
            host.setSearchPaths(stage.searchPaths());
            host.setSentinelPath(stage.sentinelPath());
            host.setPrimaryModule(QStringLiteral("shell_a"));

            QSignalSpy hostConfigSpy(&host, &ModuleHost::configFilesChanged);
            host.start();

            // shell_b has "Prepare": true, so its shortcut table row and config file
            // are already present right after start() before shell_a loads.
            ShortcutTableModel* table = host.shortcutTable();
            QVERIFY(table != nullptr);
            QCOMPARE(table->rowCount(), 1);
            QCOMPARE(table->data(table->index(0), ShortcutTableModel::ModuleIdRole).toString(),
                     QStringLiteral("shell_b"));
            QCOMPARE(table->conflictCount(), 0);

            QCOMPARE(host.configFiles().size(), 1);
            QCOMPARE(host.configFiles().first().toMap().value(QStringLiteral("ownerId")).toString(),
                     QStringLiteral("shell_b"));
            QCOMPARE(host.configFiles().first().toMap().value(QStringLiteral("ownerName")).toString(),
                     QStringLiteral("Shell B"));
            QVERIFY(!host.configFiles().first().toMap().value(QStringLiteral("hasError")).toBool());
            QVERIFY(hostConfigSpy.size() >= 1);

            // Load shell_a: now both modules contribute to the unified shortcut table
            // and trigger a cross-module normalized conflict on Meta+Alt+[.
            QVERIFY(host.loadModule(QStringLiteral("shell_a")));
            QCOMPARE(table->rowCount(), 2);
            // Primary module shell_a sorts before shell_b.
            QCOMPARE(table->data(table->index(0), ShortcutTableModel::ModuleIdRole).toString(),
                     QStringLiteral("shell_a"));
            QCOMPARE(table->data(table->index(1), ShortcutTableModel::ModuleIdRole).toString(),
                     QStringLiteral("shell_b"));
            QCOMPARE(table->conflictCount(), 1);
            QVERIFY(table->data(table->index(0), ShortcutTableModel::HasConflictRole).toBool());
            QCOMPARE(table->data(table->index(0), ShortcutTableModel::ConflictTargetsRole).toStringList(),
                     QStringList({QStringLiteral("Jump shell_b")}));

            // Editing shell_a's row stages the change into its StagingDomain (marking app dirty)
            // and clears the cross-module conflict.
            QVERIFY(!app.isDirty());
            QVERIFY(table->setSequence(0, QStringLiteral("Meta+Alt+9")));
            QVERIFY(app.isDirty());
            QCOMPARE(table->conflictCount(), 0);

            // Discarding through ApplicationController reverts the staged sequence and
            // restores the conflict via the notifier.
            app.discardAll();
            QVERIFY(!app.isDirty());
            QCOMPARE(table->conflictCount(), 1);

            // Resetting shell_a's row moves it to its default ("Meta+Alt+1"), clearing conflict.
            QVERIFY(table->resetShortcut(0));
            QCOMPARE(table->conflictCount(), 0);
            QCOMPARE(table->data(table->index(0), ShortcutTableModel::SequenceRole).toString(),
                     QStringLiteral("Meta+Alt+1"));

            // Config files: shell_a registered with initial error via updateConfigFileError().
            QCOMPARE(host.configFiles().size(), 2);
            const QVariantMap cfgA = host.configFiles().at(0).toMap();
            QCOMPARE(cfgA.value(QStringLiteral("ownerId")).toString(), QStringLiteral("shell_a"));
            QCOMPARE(cfgA.value(QStringLiteral("filePath")).toString(), QStringLiteral("/tmp/module-shell_a.json"));
            QVERIFY(cfgA.value(QStringLiteral("hasError")).toBool());
            QCOMPARE(cfgA.value(QStringLiteral("error")).toString(), QStringLiteral("Line 2: invalid JSON"));

            // Loading shell_b updates its previously prepared config file error!
            QVERIFY(host.loadModule(QStringLiteral("shell_b")));
            const QVariantMap cfgB = host.configFiles().at(1).toMap();
            QCOMPARE(cfgB.value(QStringLiteral("ownerId")).toString(), QStringLiteral("shell_b"));
            QVERIFY(cfgB.value(QStringLiteral("hasError")).toBool());
            QCOMPARE(cfgB.value(QStringLiteral("error")).toString(), QStringLiteral("Read-only directory"));

            // Clearing the error at runtime via ModuleHost::updateConfigFileError updates both host & app.
            QVERIFY(host.updateConfigFileError(QStringLiteral("shell_a"), QStringLiteral("/tmp/module-shell_a.json"),
                                               QString()));
            QVERIFY(!host.configFiles().at(0).toMap().value(QStringLiteral("hasError")).toBool());
            QVERIFY(!app.configFilesData().at(0).toMap().value(QStringLiteral("hasError")).toBool());
        }

        // Destroying ModuleHost removes its registered config files from ApplicationController.
        QCOMPARE(app.configFiles().size(), 0);
        QVERIFY(appConfigSpy.size() >= 2);
    }

    void inlinePrepareConfigFileErrorUpdateWorksOnRetry()
    {
        const auto cleanup = qScopeGuard([]() {
            qApp->setProperty("fakeShortcutSeq_shell_b", QVariant());
            qApp->setProperty("fakeConfigErrorOnLoad_shell_b", QVariant());
        });
        qApp->setProperty("fakeShortcutSeq_shell_b", QStringLiteral("Meta+Alt+2"));
        qApp->setProperty("fakeConfigErrorOnLoad_shell_b", QStringLiteral("Inline prepare error"));

        StagingHarness stage;
        QVERIFY(!stage.stage(QStringLiteral("shell_b")).isEmpty());

        // Pre-seed crash sentinel so shell_b starts DisabledAfterCrash without running prepare().
        {
            QFile sentinel(stage.sentinelPath());
            QVERIFY(sentinel.open(QIODevice::WriteOnly | QIODevice::Truncate));
            sentinel.write("{\"disabled\":[\"shell_b\"]}\n");
        }

        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setSearchPaths(stage.searchPaths());
        host.setSentinelPath(stage.sentinelPath());
        host.start();

        QCOMPARE(host.state(QStringLiteral("shell_b")), std::optional{ModuleHost::ModuleState::DisabledAfterCrash});
        QVERIFY(host.configFiles().isEmpty());

        // retryModule() runs prepare() inline right before registerInto(), which calls
        // updateConfigFileError() on the file registered during that same inline prepare().
        QString error;
        QVERIFY2(host.retryModule(QStringLiteral("shell_b"), &error), qPrintable(error));
        QCOMPARE(host.state(QStringLiteral("shell_b")), std::optional{ModuleHost::ModuleState::Loaded});
        QCOMPARE(host.configFiles().size(), 1);
        const QVariantMap cfg = host.configFiles().first().toMap();
        QCOMPARE(cfg.value(QStringLiteral("ownerId")).toString(), QStringLiteral("shell_b"));
        QCOMPARE(cfg.value(QStringLiteral("filePath")).toString(), QStringLiteral("/tmp/prepared-shell_b.json"));
        QVERIFY(cfg.value(QStringLiteral("hasError")).toBool());
        QCOMPARE(cfg.value(QStringLiteral("error")).toString(), QStringLiteral("Inline prepare error"));
    }

    void moduleSummariesArePopulatedInsideStartAndAddModuleSignals()
    {
        const auto cleanup = qScopeGuard([]() {
            qApp->setProperty("fakeShortcutSeq_shell_b", QVariant());
            qApp->setProperty("fakeConfigErrorOnLoad_shell_b", QVariant());
        });
        qApp->setProperty("fakeShortcutSeq_shell_b", QStringLiteral("Meta+Alt+3"));
        qApp->setProperty("fakeConfigErrorOnLoad_shell_b", QVariant());

        StagingHarness stage;
        QVERIFY(!stage.stage(QStringLiteral("shell_b")).isEmpty());
        QVERIFY(!stage.stage(QStringLiteral("badmetadata")).isEmpty());

        ApplicationController app;
        ModuleHost host(&app);
        host.setLiveReload(false);
        host.setSearchPaths(stage.searchPaths());
        host.setSentinelPath(stage.sentinelPath());

        bool sawPrepared = false;
        QVariantList summariesInPrepared;
        connect(&host, &ModuleHost::modulePrepared, &host, [&](const QString& id) {
            if (id == QLatin1String("shell_b")) {
                sawPrepared = true;
                summariesInPrepared = host.moduleSummaries();
            }
        });

        bool sawFailed = false;
        QVariantList summariesInFailed;
        connect(&host, &ModuleHost::moduleFailed, &host, [&](const QString& id, const QString&) {
            if (id == QLatin1String("badmetadata")) {
                sawFailed = true;
                summariesInFailed = host.moduleSummaries();
            }
        });

        host.start();

        QVERIFY(sawPrepared);
        QCOMPARE(summariesInPrepared.size(), 2);
        QCOMPARE(findSummary(summariesInPrepared, QStringLiteral("shell_b")).value(QStringLiteral("state")).toString(),
                 QStringLiteral("available"));
        QCOMPARE(
            findSummary(summariesInPrepared, QStringLiteral("badmetadata")).value(QStringLiteral("state")).toString(),
            QStringLiteral("failed"));

        QVERIFY(sawFailed);
        QCOMPARE(summariesInFailed.size(), 2);
        QCOMPARE(
            findSummary(summariesInFailed, QStringLiteral("badmetadata")).value(QStringLiteral("state")).toString(),
            QStringLiteral("failed"));

        // Live addModule() also updates summaries before modulePrepared / moduleFailed emit.
        StagingHarness liveStage;
        ApplicationController liveApp;
        ModuleHost liveHost(&liveApp);
        liveHost.setSearchPaths(liveStage.searchPaths());
        liveHost.setSentinelPath(liveStage.sentinelPath());

        bool sawLivePrepared = false;
        QVariantList liveSummariesInPrepared;
        connect(&liveHost, &ModuleHost::modulePrepared, &liveHost, [&](const QString& id) {
            if (id == QLatin1String("shell_b")) {
                sawLivePrepared = true;
                liveSummariesInPrepared = liveHost.moduleSummaries();
            }
        });
        bool sawLiveFailed = false;
        QVariantList liveSummariesInFailed;
        connect(&liveHost, &ModuleHost::moduleFailed, &liveHost, [&](const QString& id, const QString&) {
            if (id == QLatin1String("badmetadata")) {
                sawLiveFailed = true;
                liveSummariesInFailed = liveHost.moduleSummaries();
            }
        });

        liveHost.start();
        QVERIFY(liveHost.moduleSummaries().isEmpty());

        QVERIFY(!liveStage.stage(QStringLiteral("badmetadata")).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(sawLiveFailed, 10000);
        QCOMPARE(
            findSummary(liveSummariesInFailed, QStringLiteral("badmetadata")).value(QStringLiteral("state")).toString(),
            QStringLiteral("failed"));

        QVERIFY(!liveStage.stage(QStringLiteral("shell_b")).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(sawLivePrepared, 10000);
        QCOMPARE(
            findSummary(liveSummariesInPrepared, QStringLiteral("shell_b")).value(QStringLiteral("state")).toString(),
            QStringLiteral("available"));
    }
};

QTEST_MAIN(TestModuleHostShellApi)
#include "test_module_host_shell_api.moc"
