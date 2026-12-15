// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "PhosphorControl/ModuleMetadata.h"
#include "PhosphorControl/PageController.h"
#include "PhosphorControl/PageRegistry.h"
#include "PhosphorControl/SearchEntry.h"
#include "PhosphorControl/SearchRanker.h"
#include "PhosphorControl/SidebarRows.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QLocale>
#include <QString>
#include <QStringList>
#include <QTest>
#include <QUrl>
#include <QVariantList>
#include <QVector>

#include <array>
#include <memory>
#include <vector>

using namespace PhosphorControl;

namespace {

class StubPageController : public PageController
{
    Q_OBJECT
public:
    explicit StubPageController(QString id, QObject* parent = nullptr)
        : PageController(std::move(id), parent)
    {
    }
    bool isDirty() const override
    {
        return false;
    }
    void apply() override
    {
    }
    void discard() override
    {
    }
};

QVector<SearchEntry> buildCatalog(int count)
{
    QVector<SearchEntry> entries;
    entries.reserve(count);
    for (int i = 0; i < count; ++i) {
        SearchEntry e;
        e.kind = SearchEntry::Kind::Setting;
        e.pageId = QStringLiteral("cat_%1/page_%2").arg(i % 8).arg(i);
        e.title = (i % 16 == 0) ? QStringLiteral("Window Gaps & Borders %1").arg(i)
                                : QStringLiteral("Display Layout Option %1").arg(i);
        e.subtitle = QStringLiteral("Appearance › Workspace › Group %1").arg(i % 8);
        e.keywords = {
            QStringLiteral("spacing"),
            QStringLiteral("margin"),
            QStringLiteral("tiling"),
            QStringLiteral("panel-%1").arg(i),
        };
        SearchRanker::prefold(e);
        entries.push_back(std::move(e));
    }
    return entries;
}

QJsonObject buildModuleJson(int pageCount)
{
    QJsonArray categories;
    for (int c = 0; c < 4; ++c) {
        categories.append(QJsonObject{
            {QStringLiteral("Id"), QStringLiteral("cat-%1").arg(c)},
            {QStringLiteral("Name"), QStringLiteral("Category %1").arg(c)},
            {QStringLiteral("Name[de]"), QStringLiteral("Kategorie %1").arg(c)},
            {QStringLiteral("Order"), c},
        });
    }
    QJsonArray pages;
    QJsonArray search;
    for (int p = 0; p < pageCount; ++p) {
        const QString pageId = QStringLiteral("section_%1/page_%2").arg(p % 4).arg(p);
        pages.append(QJsonObject{
            {QStringLiteral("Id"), pageId},
            {QStringLiteral("Name"), QStringLiteral("Page %1").arg(p)},
            {QStringLiteral("Name[de]"), QStringLiteral("Seite %1").arg(p)},
            {QStringLiteral("Category"), QStringLiteral("cat-%1").arg(p % 4)},
            {QStringLiteral("Keywords"), QJsonArray{QStringLiteral("alpha"), QStringLiteral("beta")}},
            {QStringLiteral("Anchors"), QJsonArray{QStringLiteral("anchor_1"), QStringLiteral("anchor_2")}},
        });
        search.append(QJsonObject{
            {QStringLiteral("Page"), pageId},
            {QStringLiteral("Anchor"), QStringLiteral("anchor_1")},
            {QStringLiteral("Kind"), QStringLiteral("Setting")},
            {QStringLiteral("Title"), QStringLiteral("Setting %1").arg(p)},
            {QStringLiteral("Keywords"), QJsonArray{QStringLiteral("option"), QStringLiteral("value")}},
        });
    }
    return QJsonObject{
        {QStringLiteral("Id"), QStringLiteral("bench.module_1")},
        {QStringLiteral("ApiVersion"), 1},
        {QStringLiteral("Name"), QStringLiteral("Benchmark Module")},
        {QStringLiteral("Name[de]"), QStringLiteral("Benchmark-Modul")},
        {QStringLiteral("Description"), QStringLiteral("Module for metadata parsing benchmarks")},
        {QStringLiteral("Categories"), categories},
        {QStringLiteral("Pages"), pages},
        {QStringLiteral("Search"), search},
    };
}

} // namespace

class TestPhosphorControlBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void searchRanker_foldForSearch_64()
    {
        const std::array<QString, 8> samples = {
            QStringLiteral("window spacing"),     QStringLiteral("Window Gaps & Borders"),
            QStringLiteral("autostart daemon"),   QStringLiteral("Display Scaling Factor"),
            QStringLiteral("Café Settings"),      QStringLiteral("GRÖẞE"),
            QStringLiteral("keyboard shortcuts"), QStringLiteral("Animation Duration"),
        };
        qsizetype totalLen = 0;
        QBENCHMARK {
            qsizetype acc = 0;
            for (int r = 0; r < 8; ++r) {
                for (const QString& s : samples) {
                    acc += SearchRanker::foldForSearch(s).size();
                }
            }
            totalLen = acc;
        }
        QVERIFY(totalLen > 0);
    }

    void searchRanker_rank_256entries_limit10()
    {
        const QVector<SearchEntry> catalog = buildCatalog(256);
        const QString query = QStringLiteral("Window Gaps");
        int count = 0;
        QBENCHMARK {
            const QVector<SearchEntry> ranked = SearchRanker::rank(query, catalog, 10);
            count = static_cast<int>(ranked.size());
        }
        QCOMPARE(count, 10);
    }

    void searchRanker_closestTitle_256entries()
    {
        const QVector<SearchEntry> catalog = buildCatalog(256);
        const QString typo = QStringLiteral("Windw Gps & Boredrs 0");
        QString best;
        QBENCHMARK {
            best = SearchRanker::closestTitle(typo, catalog, 4);
        }
        QVERIFY(!best.isEmpty());
    }

    void moduleMetadata_parse_16pages()
    {
        const QJsonObject json = buildModuleJson(16);
        const QLocale locale(QStringLiteral("de_DE"));
        int pagesParsed = 0;
        qsizetype problemCount = -1;
        QBENCHMARK {
            QStringList problems;
            const ModuleMetadata meta = ModuleMetadata::parse(json, locale, &problems);
            pagesParsed = static_cast<int>(meta.pages.size());
            problemCount = problems.size();
        }
        QCOMPARE(problemCount, qsizetype{0});
        QCOMPARE(pagesParsed, 16);
    }

    void sidebarRows_build_64pages()
    {
        PageRegistry registry;
        std::vector<std::unique_ptr<StubPageController>> controllers;
        controllers.reserve(72);
        for (int c = 0; c < 8; ++c) {
            const QString catId = QStringLiteral("cat_%1").arg(c);
            controllers.push_back(std::make_unique<StubPageController>(catId));
            PageRegistry::Entry cat;
            cat.id = catId;
            cat.title = QStringLiteral("Category %1").arg(c);
            cat.controller = controllers.back().get();
            cat.isCollapsible = true;
            QVERIFY(registry.registerPage(std::move(cat)));
            for (int p = 0; p < 8; ++p) {
                const QString pageId = QStringLiteral("cat_%1/page_%2").arg(c).arg(p);
                controllers.push_back(std::make_unique<StubPageController>(pageId));
                PageRegistry::Entry page;
                page.id = pageId;
                page.parentId = catId;
                page.title = QStringLiteral("Page %1-%2").arg(c).arg(p);
                page.qmlSource = QUrl(QStringLiteral("qrc:/page.qml"));
                page.controller = controllers.back().get();
                QVERIFY(registry.registerPage(std::move(page)));
            }
        }
        SidebarRows sidebar;
        sidebar.setRegistry(&registry);
        int rows = 0;
        QBENCHMARK {
            const QVariantList flat = sidebar.build(true, QString(), QString(), QVariantMap(), QVariantMap());
            const QVariantList tree = sidebar.build(false, QString(), QString(), QVariantMap(), QVariantMap());
            rows = static_cast<int>(flat.size() + tree.size());
        }
        QCOMPARE(rows, 64 + 72);
    }
};

QTEST_GUILESS_MAIN(TestPhosphorControlBenchmark)

#include "test_control_benchmark.moc"
