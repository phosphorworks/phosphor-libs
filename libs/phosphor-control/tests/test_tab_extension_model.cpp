// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "module_fixtures.h"

#include <PhosphorControl/ApplicationController.h>
#include <PhosphorControl/ExtensionSlotModel.h>
#include <PhosphorControl/ModuleHost.h>
#include <PhosphorControl/ModuleTestHost.h>
#include <PhosphorControl/TabExtensionModel.h>
#include <PhosphorRegistry/PluginCatalog.h>

#include <QAbstractItemModelTester>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QPointer>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <memory>

using namespace PhosphorControl;
using PhosphorControlTest::fixturePath;
using PhosphorControlTest::sweepDeadStaging;
using PhosphorRegistry::PluginOrigin;
using PhosphorRegistry::PluginSearchPath;

namespace {

QVariantMap makeExtension(const QString& id, const QString& moduleId, const QString& name, const QString& icon,
                          int order, QObject* domain = nullptr, const QUrl& qmlSource = {})
{
    QVariantMap map{
        {QStringLiteral("id"), id},
        {QStringLiteral("moduleId"), moduleId},
        {QStringLiteral("moduleName"), moduleId},
        {QStringLiteral("name"), name},
        {QStringLiteral("icon"), icon},
        {QStringLiteral("order"), order},
        {QStringLiteral("modulePageId"), QString(moduleId + QStringLiteral(":own"))},
    };
    if (domain) {
        map.insert(QStringLiteral("domain"), QVariant::fromValue<QObject*>(domain));
    }
    if (qmlSource.isValid()) {
        map.insert(QStringLiteral("qmlSource"), qmlSource);
    }
    return map;
}

QStringList tabIds(const TabExtensionModel& model)
{
    QStringList ids;
    for (int row = 0; row < model.rowCount(); ++row) {
        ids.append(model.data(model.index(row), TabExtensionModel::TabIdRole).toString());
    }
    return ids;
}

bool stageModule(const QString& modulesDir, const QString& variant, const QString& fileName)
{
    const QString target = modulesDir + QLatin1Char('/') + fileName + QStringLiteral(".so");
    QFile::remove(target);
    return QFile::copy(fixturePath(variant), target);
}

} // namespace

class TestTabExtensionModel : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        sweepDeadStaging(QRegularExpression(QStringLiteral("^tab-ext-(\\d+)-")));
    }

    void modelTesterPassesAcrossChanges()
    {
        ApplicationController controller;
        QObject domainA;
        QObject domainB;
        QVariantList listed;
        QVERIFY(controller.setExtensionProvider(&controller, [&listed](const QString& pageId, const QString& slot) {
            return pageId == QLatin1String("placement:screens") && slot == QLatin1String("tabs") ? listed
                                                                                                 : QVariantList();
        }));

        TabExtensionModel model;
        QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QCOMPARE(model.slotId(), QStringLiteral("tabs"));

        model.setSettingsApp(&controller);
        model.setPageId(QStringLiteral("placement:screens"));

        model.setBuiltInTabs({
            {.tabId = QStringLiteral("assignments"),
             .title = QStringLiteral("Assignments"),
             .icon = QStringLiteral("video-display"),
             .order = 0},
            {.tabId = QStringLiteral("virtual-screens"),
             .title = QStringLiteral("Virtual screens"),
             .icon = QStringLiteral("view-split-left-right"),
             .order = 20},
        });
        QCOMPARE(tabIds(model), (QStringList{QStringLiteral("assignments"), QStringLiteral("virtual-screens")}));
        QCOMPARE(model.count(), 2);
        QCOMPARE(model.extensionCount(), 0);

        listed = {
            makeExtension(QStringLiteral("host:size-and-position"), QStringLiteral("host"),
                          QStringLiteral("Size and position"), QStringLiteral("transform-scale"), 10, &domainA,
                          QUrl(QStringLiteral("qrc:/host/Size.qml"))),
        };
        controller.notifyExtensionsChanged(QStringLiteral("placement:screens"));
        QCOMPARE(tabIds(model),
                 (QStringList{QStringLiteral("assignments"), QStringLiteral("host:size-and-position"),
                              QStringLiteral("virtual-screens")}));
        QCOMPARE(model.count(), 3);
        QCOMPARE(model.extensionCount(), 1);

        // Move and insert another extension.
        listed = {
            makeExtension(QStringLiteral("host:size-and-position"), QStringLiteral("host"),
                          QStringLiteral("Size and position"), QStringLiteral("transform-scale"), 30, &domainA,
                          QUrl(QStringLiteral("qrc:/host/Size.qml"))),
            makeExtension(QStringLiteral("early:first"), QStringLiteral("early"), QStringLiteral("First"),
                          QStringLiteral("view-grid"), -10, &domainB, QUrl(QStringLiteral("qrc:/early/First.qml"))),
        };
        controller.notifyExtensionsChanged(QStringLiteral("placement:screens"));
        QCOMPARE(tabIds(model),
                 (QStringList{QStringLiteral("early:first"), QStringLiteral("assignments"),
                              QStringLiteral("virtual-screens"), QStringLiteral("host:size-and-position")}));
        QCOMPARE(model.extensionCount(), 2);

        // Clear extensions.
        listed.clear();
        controller.notifyExtensionsChanged(QStringLiteral("placement:screens"));
        QCOMPARE(tabIds(model), (QStringList{QStringLiteral("assignments"), QStringLiteral("virtual-screens")}));
        QCOMPARE(model.extensionCount(), 0);
    }

    void mergesAndSortsDeterministically()
    {
        ApplicationController controller;
        QObject domain;
        QVariantList listed = {
            makeExtension(QStringLiteral("modb:z"), QStringLiteral("modb"), QStringLiteral("Mod B Z"),
                          QStringLiteral("icon-b"), 10, &domain, QUrl(QStringLiteral("qrc:/b/z.qml"))),
            makeExtension(QStringLiteral("moda:b"), QStringLiteral("moda"), QStringLiteral("Mod A B"),
                          QStringLiteral("icon-a-b"), 10, &domain, QUrl(QStringLiteral("qrc:/a/b.qml"))),
            makeExtension(QStringLiteral("moda:a"), QStringLiteral("moda"), QStringLiteral("Mod A A"),
                          QStringLiteral("icon-a-a"), 10, &domain, QUrl(QStringLiteral("qrc:/a/a.qml"))),
            makeExtension(QStringLiteral("modc:first"), QStringLiteral("modc"), QStringLiteral("First"),
                          QStringLiteral("icon-first"), 0, &domain, QUrl(QStringLiteral("qrc:/c/first.qml"))),
        };
        QVERIFY(controller.setExtensionProvider(&controller, [&listed](const QString& pageId, const QString& slot) {
            return pageId == QLatin1String("placement:priority") && slot == QLatin1String("tabs") ? listed
                                                                                                  : QVariantList();
        }));

        TabExtensionModel model;
        model.setSettingsApp(&controller);
        model.setPageId(QStringLiteral("placement:priority"));
        model.setBuiltInTabsVariant({
            QVariantMap{
                {QStringLiteral("id"), QStringLiteral("core-b")},
                {QStringLiteral("name"), QStringLiteral("Core B")},
                {QStringLiteral("icon"), QStringLiteral("core-icon-b")},
                {QStringLiteral("order"), 10},
                {QStringLiteral("visible"), true},
                {QStringLiteral("enabled"), false},
            },
            QVariantMap{
                {QStringLiteral("tabId"), QStringLiteral("core-a")},
                {QStringLiteral("title"), QStringLiteral("Core A")},
                {QStringLiteral("icon"), QStringLiteral("core-icon-a")},
                {QStringLiteral("order"), 0},
                {QStringLiteral("qmlSource"), QStringLiteral("qrc:/core/A.qml")},
                {QStringLiteral("properties"), QVariantMap{{QStringLiteral("mode"), QStringLiteral("a")}}},
            },
        });

        // Order 0: built-in core-a ahead of extension modc:first.
        // Order 10: built-in core-b ahead of moda:a, moda:b, modb:z.
        QCOMPARE(tabIds(model),
                 (QStringList{QStringLiteral("core-a"), QStringLiteral("modc:first"), QStringLiteral("core-b"),
                              QStringLiteral("moda:a"), QStringLiteral("moda:b"), QStringLiteral("modb:z")}));
        QCOMPARE(model.indexOfTab(QStringLiteral("moda:b")), 4);
        QCOMPARE(model.indexOfTab(QStringLiteral("missing")), -1);
        QCOMPARE(model.tabIdAt(1), QStringLiteral("modc:first"));
        QCOMPARE(model.tabIdAt(-1), QString());
        QCOMPARE(model.tabIdAt(99), QString());
        QVERIFY(model.hasTab(QStringLiteral("core-a")));
        QVERIFY(!model.hasTab(QStringLiteral("nope")));

        const QModelIndex coreA = model.index(0);
        QCOMPARE(model.data(coreA, TabExtensionModel::TitleRole).toString(), QStringLiteral("Core A"));
        QCOMPARE(model.data(coreA, TabExtensionModel::IconRole).toString(), QStringLiteral("core-icon-a"));
        QCOMPARE(model.data(coreA, TabExtensionModel::OrderRole).toInt(), 0);
        QCOMPARE(model.data(coreA, TabExtensionModel::IsExtensionRole).toBool(), false);
        QCOMPARE(model.data(coreA, TabExtensionModel::QmlSourceRole).toUrl(), QUrl(QStringLiteral("qrc:/core/A.qml")));
        QCOMPARE(model.data(coreA, TabExtensionModel::InitialPropertiesRole)
                     .toMap()
                     .value(QStringLiteral("mode"))
                     .toString(),
                 QStringLiteral("a"));
        QCOMPARE(model.data(coreA, TabExtensionModel::TabVisibleRole).toBool(), true);
        QCOMPARE(model.data(coreA, TabExtensionModel::TabEnabledRole).toBool(), true);

        const QModelIndex coreB = model.index(2);
        QCOMPARE(model.data(coreB, TabExtensionModel::TabEnabledRole).toBool(), false);

        const QModelIndex modAA = model.index(3);
        QCOMPARE(model.data(modAA, TabExtensionModel::IsExtensionRole).toBool(), true);
        QCOMPARE(model.data(modAA, TabExtensionModel::ExtensionIdRole).toString(), QStringLiteral("moda:a"));
        QCOMPARE(model.data(modAA, TabExtensionModel::ModuleIdRole).toString(), QStringLiteral("moda"));
        QCOMPARE(model.data(modAA, TabExtensionModel::IconRole).toString(), QStringLiteral("icon-a-a"));
        QCOMPARE(model.data(modAA, TabExtensionModel::OrderRole).toInt(), 10);
        QCOMPARE(model.data(modAA, TabExtensionModel::DomainRole).value<QObject*>(), &domain);
    }

    void skipsInvalidAndDuplicateTabIds()
    {
        ApplicationController controller;
        QObject domain;
        QVariantList listed = {
            makeExtension(QString(), QStringLiteral("mod"), QStringLiteral("Empty"), {}, 0, &domain),
            makeExtension(QStringLiteral("dup"), QStringLiteral("mod"), QStringLiteral("Collides BuiltIn"), {}, 1,
                          &domain),
            makeExtension(QStringLiteral("mod:ok"), QStringLiteral("mod"), QStringLiteral("First Ok"), {}, 2, &domain),
            makeExtension(QStringLiteral("mod:ok"), QStringLiteral("mod"), QStringLiteral("Dup Ok"), {}, 3, &domain),
        };
        QVERIFY(controller.setExtensionProvider(&controller, [&listed](const QString&, const QString&) {
            return listed;
        }));

        TabExtensionModel model;
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("not an object")));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("empty tabId")));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("duplicate built-in tabId")));
        model.setBuiltInTabsVariant({
            QVariant(42),
            QVariantMap{{QStringLiteral("tabId"), QString()}, {QStringLiteral("title"), QStringLiteral("Empty")}},
            QVariantMap{{QStringLiteral("tabId"), QStringLiteral("dup")},
                        {QStringLiteral("title"), QStringLiteral("Built-in Dup")}},
            QVariantMap{{QStringLiteral("tabId"), QStringLiteral("dup")},
                        {QStringLiteral("title"), QStringLiteral("Second Built-in Dup")}},
        });
        QCOMPARE(tabIds(model), QStringList{QStringLiteral("dup")});

        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("empty id")));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("duplicate tabId.*dup")));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("duplicate tabId.*mod:ok")));
        model.setSettingsApp(&controller);
        model.setPageId(QStringLiteral("p:a"));

        QCOMPARE(tabIds(model), (QStringList{QStringLiteral("dup"), QStringLiteral("mod:ok")}));
        QCOMPARE(model.data(model.index(0), TabExtensionModel::TitleRole).toString(), QStringLiteral("Built-in Dup"));
        QCOMPARE(model.data(model.index(0), TabExtensionModel::IsExtensionRole).toBool(), false);
        QCOMPARE(model.data(model.index(1), TabExtensionModel::TitleRole).toString(), QStringLiteral("First Ok"));
    }

    void updatesIncrementallyAndSurvivesDestroyedController()
    {
        auto controller = std::make_unique<ApplicationController>();
        QObject domain;
        QVariantList listed = {
            makeExtension(QStringLiteral("m:a"), QStringLiteral("m"), QStringLiteral("A"), {}, 10, &domain),
        };
        QVERIFY(controller->setExtensionProvider(controller.get(), [&listed](const QString&, const QString&) {
            return listed;
        }));

        TabExtensionModel model;
        model.setBuiltInTabs({{.tabId = QStringLiteral("base"), .title = QStringLiteral("Base"), .order = 0}});
        model.setSettingsApp(controller.get());
        model.setPageId(QStringLiteral("p:page"));
        QCOMPARE(tabIds(model), (QStringList{QStringLiteral("base"), QStringLiteral("m:a")}));

        QSignalSpy resetSpy(&model, &QAbstractItemModel::modelReset);
        QSignalSpy insertSpy(&model, &QAbstractItemModel::rowsInserted);
        QSignalSpy removeSpy(&model, &QAbstractItemModel::rowsRemoved);

        listed.append(makeExtension(QStringLiteral("m:b"), QStringLiteral("m"), QStringLiteral("B"), {}, 20, &domain));
        controller->notifyExtensionsChanged(QStringLiteral("p:page"));
        QCOMPARE(resetSpy.count(), 0);
        QCOMPARE(insertSpy.count(), 1);
        QCOMPARE(tabIds(model), (QStringList{QStringLiteral("base"), QStringLiteral("m:a"), QStringLiteral("m:b")}));

        controller.reset();
        QCOMPARE(resetSpy.count(), 0);
        QVERIFY(removeSpy.count() >= 1);
        QCOMPARE(model.settingsApp(), nullptr);
        QCOMPARE(model.extensionCount(), 0);
        QCOMPARE(tabIds(model), QStringList{QStringLiteral("base")});
    }

    void loadsMultipleModuleTabsThroughModuleHostAndHandlesRemoval()
    {
        QTemporaryDir root(
            QStringLiteral(PHOSPHOR_CONTROL_STAGING_DIR "/tab-ext-%1-XXXXXX").arg(QCoreApplication::applicationPid()));
        QVERIFY(root.isValid());
        const QString modulesDir = root.filePath(QStringLiteral("control"));
        QVERIFY(QDir().mkpath(modulesDir));
        QVERIFY(stageModule(modulesDir, QStringLiteral("tabtarget"), QStringLiteral("tabtarget")));
        QVERIFY(stageModule(modulesDir, QStringLiteral("tabexta"), QStringLiteral("tabexta")));
        QVERIFY(stageModule(modulesDir, QStringLiteral("tabextb"), QStringLiteral("tabextb")));

        ApplicationController controller;
        ModuleHost host(&controller);
        host.setSearchPaths({PluginSearchPath{modulesDir, PluginOrigin::Development}});
        host.setSentinelPath(root.filePath(QStringLiteral("loading")));
        host.setConfigRedirect(root.filePath(QStringLiteral("config")));
        host.setLiveReload(true);
        host.start();

        // Remove tabextb before it loads: its extensions drop immediately.
        QVERIFY(QFile::remove(modulesDir + QStringLiteral("/tabextb.so")));
        QTRY_COMPARE_WITH_TIMEOUT(host.extensionsOn(QStringLiteral("tabtarget:priority")).size(), 2, 10000);
        QVERIFY(host.extensionsOn(QStringLiteral("tabtarget:screens")).isEmpty());

        TabExtensionModel priorityModel;
        priorityModel.setSettingsApp(&controller);
        priorityModel.setPageId(QStringLiteral("tabtarget:priority"));
        priorityModel.setSlotId(QStringLiteral("tabs"));
        // Target page has not loaded yet, so no tabs are listed.
        QCOMPARE(priorityModel.count(), 0);

        ExtensionSlotModel slotModel;
        slotModel.setSettingsApp(&controller);
        slotModel.setPageId(QStringLiteral("tabtarget:priority"));
        slotModel.setSlotId(QStringLiteral("tabs"));

        // Opening the target page loads tabtarget and tabexta.
        controller.setCurrentPageId(QStringLiteral("tabtarget:priority"));
        QCOMPARE(tabIds(priorityModel),
                 (QStringList{QStringLiteral("tabexta:mode-a"), QStringLiteral("tabexta:mode-b")}));
        QCOMPARE(priorityModel.extensionCount(), 2);

        // Screens page starts with only its built-in tabs while tabextb is absent.
        TabExtensionModel screensModel;
        screensModel.setSettingsApp(&controller);
        screensModel.setPageId(QStringLiteral("tabtarget:screens"));
        screensModel.setSlotId(QStringLiteral("tabs"));
        screensModel.setBuiltInTabs({
            {.tabId = QStringLiteral("assignments"), .title = QStringLiteral("Assignments"), .order = 0},
            {.tabId = QStringLiteral("virtual-screens"), .title = QStringLiteral("Virtual screens"), .order = 20},
        });
        QCOMPARE(tabIds(screensModel), (QStringList{QStringLiteral("assignments"), QStringLiteral("virtual-screens")}));
        QCOMPARE(screensModel.extensionCount(), 0);

        // Re-staging tabextb while priority is open loads it live and inserts its tabs in order.
        QVERIFY(stageModule(modulesDir, QStringLiteral("tabextb"), QStringLiteral("tabextb")));
        QTRY_COMPARE_WITH_TIMEOUT(priorityModel.count(), 3, 10000);
        QCOMPARE(tabIds(priorityModel),
                 (QStringList{QStringLiteral("tabexta:mode-a"), QStringLiteral("tabextb:mode-tie"),
                              QStringLiteral("tabexta:mode-b")}));
        QCOMPARE(priorityModel.extensionCount(), 3);
        QCOMPARE(priorityModel.data(priorityModel.index(0), TabExtensionModel::TitleRole).toString(),
                 QStringLiteral("Mode A"));
        QCOMPARE(priorityModel.data(priorityModel.index(0), TabExtensionModel::IconRole).toString(),
                 QStringLiteral("view-grid"));
        QCOMPARE(priorityModel.data(priorityModel.index(0), TabExtensionModel::OrderRole).toInt(), 10);
        QVERIFY(priorityModel.data(priorityModel.index(0), TabExtensionModel::DomainRole).value<QObject*>() != nullptr);
        QVERIFY(priorityModel.data(priorityModel.index(0), TabExtensionModel::QmlSourceRole).toUrl().isValid());

        // ExtensionSlotModel also exposes IconRole, OrderRole and indexOfExtension.
        QCOMPARE(slotModel.count(), 3);
        QCOMPARE(slotModel.indexOfExtension(QStringLiteral("tabextb:mode-tie")), 1);
        QCOMPARE(slotModel.indexOfExtension(QStringLiteral("missing")), -1);
        QCOMPARE(slotModel.data(slotModel.index(1), ExtensionSlotModel::IconRole).toString(),
                 QStringLiteral("view-columns"));
        QCOMPARE(slotModel.data(slotModel.index(2), ExtensionSlotModel::OrderRole).toInt(), 20);

        // Screens page merges built-in tabs with tabextb's "Size and position" tab.
        QCOMPARE(tabIds(screensModel),
                 (QStringList{QStringLiteral("assignments"), QStringLiteral("tabextb:size-and-position"),
                              QStringLiteral("virtual-screens")}));
        QCOMPARE(screensModel.extensionCount(), 1);
        QCOMPARE(screensModel.data(screensModel.index(1), TabExtensionModel::TitleRole).toString(),
                 QStringLiteral("Size and position"));
        QCOMPARE(screensModel.data(screensModel.index(1), TabExtensionModel::IconRole).toString(),
                 QStringLiteral("transform-scale"));
    }

    void validatesTabExtensionModuleThroughModuleTestHost()
    {
        ModuleTestHost host(fixturePath(QStringLiteral("tabextb")));
        host.setStagingDirectory(QStringLiteral(PHOSPHOR_CONTROL_STAGING_DIR));
        host.addTargetModule(fixturePath(QStringLiteral("tabtarget")));
        const QStringList problems = host.run();
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QLatin1Char('\n'))));
    }

    void emitsExactChangedRolesAndRoundTripsIconName()
    {
        TabExtensionModel model;
        model.setBuiltInTabs({
            {.tabId = QStringLiteral("core"),
             .title = QStringLiteral("Core"),
             .icon = QStringLiteral("view-grid"),
             .order = 0,
             .qmlSource = QUrl(QStringLiteral("qrc:/core.qml")),
             .properties = {{QStringLiteral("tag"), QStringLiteral("v1")}},
             .visible = true,
             .enabled = true},
        });

        const QVariantList variant = model.builtInTabsVariant();
        QCOMPARE(variant.size(), 1);
        const QVariantMap entry = variant.first().toMap();
        QVERIFY(entry.contains(QStringLiteral("iconName")));
        QCOMPARE(entry.value(QStringLiteral("iconName")).toString(), QStringLiteral("view-grid"));

        QSignalSpy dataSpy(&model, &QAbstractItemModel::dataChanged);
        model.setBuiltInTabs({
            {.tabId = QStringLiteral("core"),
             .title = QStringLiteral("Core Updated"),
             .icon = QStringLiteral("view-grid"),
             .order = 0,
             .qmlSource = QUrl(QStringLiteral("qrc:/core.qml")),
             .properties = {{QStringLiteral("tag"), QStringLiteral("v1")}},
             .visible = true,
             .enabled = false},
        });

        QCOMPARE(dataSpy.count(), 1);
        const QList<int> roles = dataSpy.first().at(2).value<QList<int>>();
        QCOMPARE(roles, (QList<int>{TabExtensionModel::TitleRole, TabExtensionModel::TabEnabledRole}));
    }

    void maintainsLiveExtensionCountDuringRowSignals()
    {
        ApplicationController controller;
        QObject domain;
        QVariantList listed;
        QVERIFY(controller.setExtensionProvider(&controller, [&listed](const QString&, const QString&) {
            return listed;
        }));

        TabExtensionModel model;
        model.setBuiltInTabs({{.tabId = QStringLiteral("base"), .title = QStringLiteral("Base"), .order = 0}});
        model.setSettingsApp(&controller);
        model.setPageId(QStringLiteral("p:page"));

        auto liveExtensionRows = [&model]() {
            int n = 0;
            for (int r = 0; r < model.rowCount(); ++r) {
                if (model.data(model.index(r), TabExtensionModel::IsExtensionRole).toBool()) {
                    ++n;
                }
            }
            return n;
        };

        int insertChecks = 0;
        int removeChecks = 0;
        bool mismatch = false;
        connect(&model, &QAbstractItemModel::rowsInserted, this, [&]() {
            ++insertChecks;
            if (model.extensionCount() != liveExtensionRows()) {
                mismatch = true;
            }
        });
        connect(&model, &QAbstractItemModel::rowsRemoved, this, [&]() {
            ++removeChecks;
            if (model.extensionCount() != liveExtensionRows()) {
                mismatch = true;
            }
        });

        listed = {
            makeExtension(QStringLiteral("m:a"), QStringLiteral("m"), QStringLiteral("A"), {}, 10, &domain),
            makeExtension(QStringLiteral("m:b"), QStringLiteral("m"), QStringLiteral("B"), {}, 20, &domain),
        };
        controller.notifyExtensionsChanged(QStringLiteral("p:page"));
        QCOMPARE(insertChecks, 2);
        QVERIFY(!mismatch);

        listed.removeFirst();
        controller.notifyExtensionsChanged(QStringLiteral("p:page"));
        QCOMPARE(removeChecks, 1);
        QVERIFY(!mismatch);

        listed.clear();
        controller.notifyExtensionsChanged(QStringLiteral("p:page"));
        QCOMPARE(removeChecks, 2);
        QVERIFY(!mismatch);
    }

    void survivesSelfDestructionInSignals()
    {
        auto controller = std::make_unique<ApplicationController>();
        QObject domain;
        QVariantList listed = {
            makeExtension(QStringLiteral("m:a"), QStringLiteral("m"), QStringLiteral("A"), {}, 10, &domain),
        };
        QVERIFY(controller->setExtensionProvider(controller.get(), [&listed](const QString&, const QString&) {
            return listed;
        }));

        std::unique_ptr<TabExtensionModel> model = std::make_unique<TabExtensionModel>();
        QPointer<TabExtensionModel> weak(model.get());
        model->setSettingsApp(controller.get());
        model->setPageId(QStringLiteral("p:page"));
        connect(model.get(), &TabExtensionModel::settingsAppChanged, model.get(), [&model]() {
            model.reset();
        });

        controller.reset();
        QVERIFY(weak.isNull());

        // Also test destruction during rowsInserted.
        controller = std::make_unique<ApplicationController>();
        QVERIFY(controller->setExtensionProvider(controller.get(), [&listed](const QString&, const QString&) {
            return listed;
        }));
        model = std::make_unique<TabExtensionModel>();
        weak = model.get();
        connect(model.get(), &QAbstractItemModel::rowsInserted, model.get(), [&model]() {
            model.reset();
        });
        model->setSettingsApp(controller.get());
        model->setPageId(QStringLiteral("p:page"));
        QVERIFY(weak.isNull());
    }
};

QTEST_MAIN(TestTabExtensionModel)
#include "test_tab_extension_model.moc"
