// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "FakePhysicalScreenSource.h"

#include <PhosphorIdentity/VirtualScreenId.h>
#include <PhosphorScreens/InMemoryConfigStore.h>
#include <PhosphorScreens/Manager.h>
#include <PhosphorScreens/PhysicalScreen.h>
#include <PhosphorScreens/ScreenIdentity.h>
#include <PhosphorScreens/ScreenInfo.h>
#include <PhosphorScreens/Swapper.h>
#include <PhosphorScreens/VirtualScreen.h>

#include <QGuiApplication>
#include <QLoggingCategory>
#include <QPoint>
#include <QRect>
#include <QRectF>
#include <QScreen>
#include <QSize>
#include <QTest>
#include <QVector>

using PhosphorScreens::FakePhysicalScreenSource;
using PhosphorScreens::InMemoryConfigStore;
using PhosphorScreens::PhysicalScreen;
using PhosphorScreens::ScreenInfo;
using PhosphorScreens::ScreenManager;
using PhosphorScreens::ScreenManagerConfig;
using PhosphorScreens::VirtualScreenConfig;
using PhosphorScreens::VirtualScreenDef;
using PhosphorScreens::VirtualScreenSwapper;

namespace {

VirtualScreenConfig makeGridConfig(const QString& physId, int cols, int rows)
{
    VirtualScreenConfig cfg;
    cfg.physicalScreenId = physId;
    cfg.screens.reserve(cols * rows);
    const qreal w = 1.0 / static_cast<qreal>(cols);
    const qreal h = 1.0 / static_cast<qreal>(rows);
    int idx = 0;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            VirtualScreenDef def;
            def.index = idx;
            def.id = PhosphorIdentity::VirtualScreenId::make(physId, idx);
            def.physicalScreenId = physId;
            def.displayName = QStringLiteral("VS-%1").arg(idx);
            def.region = QRectF(c * w, r * h, w, h);
            cfg.screens.append(def);
            ++idx;
        }
    }
    return cfg;
}

struct MultiMonitorFixture
{
    FakePhysicalScreenSource source;
    ScreenManager mgr;
    QStringList physIds;
    QStringList vsIds;
    QVector<PhysicalScreen> physScreens;

    explicit MultiMonitorFixture(bool withVirtualScreens)
        : mgr(ScreenManagerConfig{.physicalScreenSource = &source, .useGeometrySensors = false})
    {
        const struct
        {
            const char* name;
            const char* id;
            QRect geom;
            QRect avail;
            QSize pixels;
        } specs[] = {
            {"DP-1", "Dell:U2722D:1001", QRect(0, 0, 2560, 1440), QRect(0, 36, 2560, 1404), QSize(3840, 2160)},
            {"DP-2", "Dell:U2722D:1002", QRect(2560, 0, 2560, 1440), QRect(2560, 0, 2560, 1396), QSize(3840, 2160)},
            {"HDMI-A-1", "LG:UltraWide:2001", QRect(5120, 0, 3440, 1440), QRect(5120, 32, 3440, 1408),
             QSize(3440, 1440)},
            {"HDMI-A-2", "BenQ:PD2700U:3001", QRect(0, 1440, 1920, 1080), QRect(0, 1440, 1920, 1040),
             QSize(3840, 2160)},
        };

        for (const auto& s : specs) {
            const QString name = QString::fromLatin1(s.name);
            const QString id = QString::fromLatin1(s.id);
            source.addScreen(name, s.geom, id);
            physIds.append(id);
        }
        mgr.start();
        for (const auto& s : specs) {
            const QString name = QString::fromLatin1(s.name);
            const QString id = QString::fromLatin1(s.id);
            mgr.setCompositorAvailableGeometry(name, s.avail);
            mgr.setCompositorPixelSize(name, s.pixels);
            mgr.acceptCompositorPixelSize(name);
            physScreens.append(mgr.physicalScreenFor(id));
        }

        if (withVirtualScreens) {
            for (int i = 0; i < 3; ++i) {
                const VirtualScreenConfig cfg = makeGridConfig(physIds[i], 2, 2);
                mgr.setVirtualScreenConfig(physIds[i], cfg);
                for (const auto& vs : cfg.screens) {
                    vsIds.append(vs.id);
                }
            }
            // Prime caches for steady-state queries.
            for (const QString& vsId : std::as_const(vsIds)) {
                (void)mgr.screenGeometry(vsId);
            }
        }
    }
};

} // namespace

class TestScreensBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:

    void initTestCase()
    {
        QLoggingCategory::setFilterRules(QStringLiteral("phosphor.screens.debug=false\nphosphor.screens.info=false"));
    }

    void effectiveScreenAt_physical()
    {
        MultiMonitorFixture f(/*withVirtualScreens=*/false);
        const QPoint pts[] = {
            QPoint(100, 100),
            QPoint(3000, 700),
            QPoint(6000, 500),
            QPoint(800, 2000),
        };
        qsizetype sink = 0;
        QBENCHMARK {
            for (const QPoint& pt : pts) {
                sink += f.mgr.effectiveScreenAt(pt).size();
            }
        }
        QVERIFY(sink > 0);
    }

    void effectiveScreenAt_virtual()
    {
        MultiMonitorFixture f(/*withVirtualScreens=*/true);
        const QPoint pts[] = {
            QPoint(300, 300),  QPoint(1900, 1000), QPoint(3000, 200), QPoint(4400, 1100),
            QPoint(5500, 300), QPoint(7500, 1200), QPoint(900, 2000),
        };
        qsizetype sink = 0;
        QBENCHMARK {
            for (const QPoint& pt : pts) {
                sink += f.mgr.effectiveScreenAt(pt).size();
            }
        }
        QVERIFY(sink > 0);
    }

    void virtualScreenAt_nearestFallback()
    {
        MultiMonitorFixture f(/*withVirtualScreens=*/true);
        const QString physId = f.physIds.first();
        const QPoint outsidePts[] = {
            QPoint(-100, 500),
            QPoint(3000, 500),
            QPoint(1280, -50),
            QPoint(1280, 2000),
        };
        qsizetype sink = 0;
        QBENCHMARK {
            for (const QPoint& pt : outsidePts) {
                sink += f.mgr.virtualScreenAt(pt, physId).size();
            }
        }
        QVERIFY(sink > 0);
    }

    void screenGeometry_virtualHit()
    {
        MultiMonitorFixture f(/*withVirtualScreens=*/true);
        qint64 sink = 0;
        QBENCHMARK {
            for (const QString& id : std::as_const(f.vsIds)) {
                sink += f.mgr.screenGeometry(id).width();
            }
        }
        QVERIFY(sink > 0);
    }

    void screenAvailableGeometry_virtualHit()
    {
        MultiMonitorFixture f(/*withVirtualScreens=*/true);
        qint64 sink = 0;
        QBENCHMARK {
            for (const QString& id : std::as_const(f.vsIds)) {
                sink += f.mgr.screenAvailableGeometry(id).height();
            }
        }
        QVERIFY(sink > 0);
    }

    void physicalEdgesFor_virtualHit()
    {
        MultiMonitorFixture f(/*withVirtualScreens=*/true);
        qint64 sink = 0;
        QBENCHMARK {
            for (const QString& id : std::as_const(f.vsIds)) {
                const auto edges = f.mgr.physicalEdgesFor(id);
                sink += qint64(edges.left) + qint64(edges.top) + qint64(edges.right) + qint64(edges.bottom);
            }
        }
        QVERIFY(sink > 0);
    }

    void physicalScreenFor_virtualHit()
    {
        MultiMonitorFixture f(/*withVirtualScreens=*/true);
        qint64 sink = 0;
        QBENCHMARK {
            for (const QString& id : std::as_const(f.vsIds)) {
                sink += f.mgr.physicalScreenFor(id).geometry.width();
            }
        }
        QVERIFY(sink > 0);
    }

    void pixelSize_virtualHit()
    {
        MultiMonitorFixture f(/*withVirtualScreens=*/true);
        qint64 sink = 0;
        QBENCHMARK {
            for (const QString& id : std::as_const(f.vsIds)) {
                if (const auto sz = f.mgr.pixelSize(id)) {
                    sink += sz->width();
                }
                sink += qint64(f.mgr.isPixelSizeReported(id));
            }
        }
        QVERIFY(sink > 0);
    }

    void actualAvailableGeometry_physical()
    {
        MultiMonitorFixture f(/*withVirtualScreens=*/false);
        qint64 sink = 0;
        QBENCHMARK {
            for (const PhysicalScreen& s : std::as_const(f.physScreens)) {
                sink += f.mgr.actualAvailableGeometry(s).height();
            }
        }
        QVERIFY(sink > 0);
    }

    void virtualScreenConfig_isValid_8screens()
    {
        const QString physId = QStringLiteral("Dell:U2722D:115107");
        const VirtualScreenConfig cfg = makeGridConfig(physId, 4, 2);
        qint64 sink = 0;
        QBENCHMARK {
            sink += qint64(VirtualScreenConfig::isValid(cfg, physId, 8));
        }
        QVERIFY(sink > 0);
    }

    void virtualScreenConfig_rotateRegions_4screens()
    {
        const QString physId = QStringLiteral("Dell:U2722D:115107");
        VirtualScreenConfig cfg = makeGridConfig(physId, 2, 2);
        const QVector<QString> ring{cfg.screens[0].id, cfg.screens[1].id, cfg.screens[3].id, cfg.screens[2].id};
        qint64 sink = 0;
        QBENCHMARK {
            sink += qint64(cfg.rotateRegions(ring, true));
        }
        QVERIFY(sink > 0);
    }

    void swapper_swapInDirection()
    {
        const QString physId = QStringLiteral("Dell:U2722D:115107");
        InMemoryConfigStore store;
        store.save(physId, makeGridConfig(physId, 2, 2));
        VirtualScreenSwapper swapper(&store);
        const QString vs0 = PhosphorIdentity::VirtualScreenId::make(physId, 0);
        const QString right = QStringLiteral("right");
        const QString left = QStringLiteral("left");
        qint64 sink = 0;
        QBENCHMARK {
            sink += qint64(swapper.swapInDirection(vs0, right) == VirtualScreenSwapper::Result::Ok);
            sink += qint64(swapper.swapInDirection(vs0, left) == VirtualScreenSwapper::Result::Ok);
        }
        QVERIFY(sink > 0);
    }

    void swapper_rotate()
    {
        const QString physId = QStringLiteral("Dell:U2722D:115107");
        InMemoryConfigStore store;
        store.save(physId, makeGridConfig(physId, 2, 2));
        VirtualScreenSwapper swapper(&store);
        qint64 sink = 0;
        QBENCHMARK {
            sink += qint64(swapper.rotate(physId, true) == VirtualScreenSwapper::Result::Ok);
        }
        QVERIFY(sink > 0);
    }

    void screenInfoListToVariantList_8screens()
    {
        QList<ScreenInfo> infos;
        infos.reserve(8);
        for (int i = 0; i < 4; ++i) {
            ScreenInfo p;
            p.name = QStringLiteral("DP-%1").arg(i + 1);
            p.manufacturer = QStringLiteral("Dell");
            p.model = QStringLiteral("U2722D");
            p.width = 2560;
            p.height = 1440;
            p.x = i * 2560;
            p.y = 0;
            p.isPrimary = (i == 0);
            p.screenId = QStringLiteral("Dell:U2722D:%1").arg(1000 + i);
            p.connectorName = p.name;
            infos.append(p);

            ScreenInfo v = p;
            v.isVirtualScreen = true;
            v.virtualIndex = i;
            v.screenId = PhosphorIdentity::VirtualScreenId::make(p.screenId, i);
            v.width = 1280;
            infos.append(v);
        }
        qsizetype sink = 0;
        QBENCHMARK {
            sink += PhosphorScreens::screenInfoListToVariantList(infos).size();
        }
        QVERIFY(sink > 0);
    }

    void screenIdentity_findByIdOrName_virtual()
    {
        const auto screens = QGuiApplication::screens();
        if (screens.isEmpty() || screens.first()->name().isEmpty()) {
            QSKIP("Offscreen QPA has no named screens");
        }
        PhosphorScreens::ScreenIdentity::reset();
        const QString id = PhosphorScreens::ScreenIdentity::identifierFor(screens.first());
        const QString vsId = PhosphorIdentity::VirtualScreenId::make(id, 0);
        // Prime reverse cache.
        QVERIFY(PhosphorScreens::ScreenIdentity::findByIdOrName(vsId) == screens.first());
        qint64 sink = 0;
        QBENCHMARK {
            sink += qint64(PhosphorScreens::ScreenIdentity::findByIdOrName(vsId) != nullptr);
        }
        QVERIFY(sink > 0);
    }
};

QTEST_MAIN(TestScreensBenchmark)
#include "test_screens_benchmark.moc"
