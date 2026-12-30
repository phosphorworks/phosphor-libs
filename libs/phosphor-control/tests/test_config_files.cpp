// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QVariantMap>

#include <optional>

#include <PhosphorControl/ApplicationController.h>
#include <PhosphorControl/ConfigFileEntry.h>
#include <PhosphorControl/ModuleHost.h>

#ifdef PHOSPHOR_CONTROL_FIXTURE_DIR
#include "module_fixtures.h"
#include <PhosphorRegistry/PluginCatalog.h>
#endif

using PhosphorControl::ApplicationController;
using PhosphorControl::ConfigFileEntry;
using PhosphorControl::ModuleHost;

class TestConfigFiles : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void registersUpdatesAndRemovesPerOwnerConfigFiles()
    {
        ApplicationController app;
        QSignalSpy spy(&app, &ApplicationController::configFilesChanged);

        // Validation rejects empty/control-char ownerId, relative/qrc/control-char paths, and directories.
        QVERIFY(!app.registerConfigFile(
            ConfigFileEntry{QString(), QStringLiteral("Name"), QStringLiteral("/etc/app.json")}));
        QVERIFY(!app.registerConfigFile(
            ConfigFileEntry{QStringLiteral("owner\na"), QStringLiteral("Name"), QStringLiteral("/etc/app.json")}));
        QVERIFY(!app.registerConfigFile(
            ConfigFileEntry{QStringLiteral("owner-a"), QStringLiteral("Owner A"), QStringLiteral("relative.json")}));
        QVERIFY(!app.registerConfigFile(
            ConfigFileEntry{QStringLiteral("owner-a"), QStringLiteral("Owner A"), QStringLiteral(":/embedded.json")}));
        QVERIFY(!app.registerConfigFile(
            ConfigFileEntry{QStringLiteral("owner-a"), QStringLiteral("Owner A"), QStringLiteral("/etc/app\n.json")}));
        QVERIFY(!app.registerConfigFile(
            ConfigFileEntry{QStringLiteral("owner-a"), QStringLiteral("Owner A"), QStringLiteral("/etc/dir/")}));
        QCOMPARE(spy.size(), 0);

        // Register files across two owners out of alphabetical order.
        ConfigFileEntry bFile;
        bFile.ownerId = QStringLiteral("owner-b");
        bFile.ownerName = QStringLiteral("Owner B");
        bFile.filePath = QStringLiteral("/tmp/owner-b/config.json");
        bFile.error = QStringLiteral("Parse error on line 3");
        bFile.hasError = false; // Normalized to true because error is non-empty.
        bFile.canOpen = true;
        QVERIFY(app.registerConfigFile(bFile));

        ConfigFileEntry aFile;
        aFile.ownerId = QStringLiteral("owner-a");
        aFile.filePath = QStringLiteral("/tmp/owner-a/settings.json");
        aFile.canOpen = false;
        QVERIFY(app.registerConfigFile(aFile));

        QCOMPARE(spy.size(), 2);

        // Deterministic ordering by ownerId ascending.
        const QList<ConfigFileEntry> entries = app.configFiles();
        QCOMPARE(entries.size(), 2);
        QCOMPARE(entries.at(0).ownerId, QStringLiteral("owner-a"));
        QCOMPARE(entries.at(0).ownerName, QStringLiteral("owner-a")); // Fallback when empty.
        QVERIFY(!entries.at(0).hasError);
        QVERIFY(!entries.at(0).canOpen);
        QCOMPARE(entries.at(1).ownerId, QStringLiteral("owner-b"));
        QCOMPARE(entries.at(1).ownerName, QStringLiteral("Owner B"));
        QVERIFY(entries.at(1).hasError);
        QCOMPARE(entries.at(1).error, QStringLiteral("Parse error on line 3"));
        QVERIFY(entries.at(1).canOpen);

        // QML data matches exact key contract.
        const QVariantList qmlList = app.configFilesData();
        QCOMPARE(qmlList.size(), 2);
        const QVariantMap second = qmlList.at(1).toMap();
        QCOMPARE(second.value(QStringLiteral("ownerId")).toString(), QStringLiteral("owner-b"));
        QCOMPARE(second.value(QStringLiteral("ownerName")).toString(), QStringLiteral("Owner B"));
        QCOMPARE(second.value(QStringLiteral("filePath")).toString(), QStringLiteral("/tmp/owner-b/config.json"));
        QCOMPARE(second.value(QStringLiteral("error")).toString(), QStringLiteral("Parse error on line 3"));
        QVERIFY(second.value(QStringLiteral("hasError")).toBool());
        QVERIFY(second.value(QStringLiteral("canOpen")).toBool());

        // Re-registering identical entry is a no-op (no signal).
        QVERIFY(app.registerConfigFile(aFile));
        QCOMPARE(spy.size(), 2);

        // updateConfigFileError updates error and emits only on change.
        QVERIFY(!app.updateConfigFileError(QStringLiteral("unknown"), QStringLiteral("/tmp/x.json"),
                                           QStringLiteral("bad")));
        QVERIFY(app.updateConfigFileError(QStringLiteral("owner-a"), QStringLiteral("/tmp/owner-a/settings.json"),
                                          QStringLiteral("Permission denied")));
        QCOMPARE(spy.size(), 3);
        QVERIFY(app.configFiles().at(0).hasError);
        QCOMPARE(app.configFiles().at(0).error, QStringLiteral("Permission denied"));

        // Same error again emits nothing.
        QVERIFY(app.updateConfigFileError(QStringLiteral("owner-a"), QStringLiteral("/tmp/owner-a/settings.json"),
                                          QStringLiteral("Permission denied")));
        QCOMPARE(spy.size(), 3);

        // Empty error clears hasError.
        QVERIFY(app.updateConfigFileError(QStringLiteral("owner-a"), QStringLiteral("/tmp/owner-a/settings.json"),
                                          QString()));
        QCOMPARE(spy.size(), 4);
        QVERIFY(!app.configFiles().at(0).hasError);
        QVERIFY(app.configFiles().at(0).error.isEmpty());

        app.removeConfigFiles(QStringLiteral("owner-a"));
        QCOMPARE(spy.size(), 5);
        QCOMPARE(app.configFiles().size(), 1);
        QCOMPARE(app.configFiles().at(0).ownerId, QStringLiteral("owner-b"));
    }

    void prunesEntriesWhenOwnerIsDestroyed()
    {
        ApplicationController app;
        QSignalSpy spy(&app, &ApplicationController::configFilesChanged);

        auto* owner = new QObject();
        ConfigFileEntry owned;
        owned.ownerId = QStringLiteral("owned-mod");
        owned.ownerName = QStringLiteral("Owned Module");
        owned.filePath = QStringLiteral("/tmp/owned/config.json");
        QVERIFY(app.registerConfigFile(owned, owner));
        QCOMPARE(app.configFiles().size(), 1);

        delete owner;
        QCoreApplication::processEvents();
        QCOMPARE(app.configFiles().size(), 0);
        QCOMPARE(spy.size(), 2);
    }

#ifdef PHOSPHOR_CONTROL_FIXTURE_DIR
    void moduleContextRejectsForeignOwnerId()
    {
        PhosphorControlTest::sweepDeadStaging(QRegularExpression(QStringLiteral("^cfgfiles-(\\d+)-")));
        QTemporaryDir dir(QStringLiteral(PHOSPHOR_CONTROL_STAGING_DIR)
                          + QStringLiteral("/cfgfiles-%1-XXXXXX").arg(QCoreApplication::applicationPid()));
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("control")));
        const QString dst = dir.path() + QStringLiteral("/control/shell_a.so");
        QVERIFY(QFile::copy(PhosphorControlTest::fixturePath(QStringLiteral("shell_a")), dst));

        const auto cleanup = qScopeGuard([]() {
            qApp->setProperty("fakeConfigOwnerId_shell_a", QVariant());
            qApp->setProperty("fakeConfigError_shell_a", QVariant());
            qApp->setProperty("fakeShortcutSeq_shell_a", QVariant());
        });

        // Foreign ownerId is refused and recorded as a module registration error.
        qApp->setProperty("fakeConfigOwnerId_shell_a", QStringLiteral("foreign-module"));
        {
            ApplicationController app;
            ModuleHost host(&app);
            host.setLiveReload(false);
            host.setSearchPaths({PhosphorRegistry::PluginSearchPath{dir.path() + QStringLiteral("/control"),
                                                                    PhosphorRegistry::PluginOrigin::Development}});
            host.setSentinelPath(dir.path() + QStringLiteral("/sentinel-foreign"));
            host.start();

            QString error;
            QVERIFY(!host.loadModule(QStringLiteral("shell_a"), &error));
            QVERIFY2(error.contains(QStringLiteral("foreign-module")), qPrintable(error));
            QCOMPARE(host.state(QStringLiteral("shell_a")), std::optional{ModuleHost::ModuleState::Failed});
            QVERIFY(host.configFiles().isEmpty());
        }

        // Explicit matching ownerId succeeds and owns the entry under its module id.
        qApp->setProperty("fakeConfigOwnerId_shell_a", QStringLiteral("shell_a"));
        {
            ApplicationController app;
            ModuleHost host(&app);
            host.setLiveReload(false);
            host.setSearchPaths({PhosphorRegistry::PluginSearchPath{dir.path() + QStringLiteral("/control"),
                                                                    PhosphorRegistry::PluginOrigin::Development}});
            host.setSentinelPath(dir.path() + QStringLiteral("/sentinel-own"));
            host.start();

            QString error;
            QVERIFY2(host.loadModule(QStringLiteral("shell_a"), &error), qPrintable(error));
            QCOMPARE(host.configFiles().size(), 1);
            QCOMPARE(host.configFiles().first().toMap().value(QStringLiteral("ownerId")).toString(),
                     QStringLiteral("shell_a"));
        }
    }
#endif
};

QTEST_MAIN(TestConfigFiles)
#include "test_config_files.moc"
