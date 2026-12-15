// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorWayland/BackgroundEffect.h>
#include <PhosphorWayland/CompositorLost.h>
#include <PhosphorWayland/LayerSurface.h>

#include <QObject>
#include <QRegion>
#include <QTest>
#include <QWindow>

#include <memory>
#include <vector>

using namespace PhosphorWayland;

class TestWaylandBenchmark : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<QWindow> m_blurWindow;
    QRegion m_regionA;
    QRegion m_regionB;
    std::vector<std::unique_ptr<QWindow>> m_layerWindows;

private Q_SLOTS:
    void initTestCase()
    {
        m_regionA = QRegion(0, 0, 400, 32) + QRegion(100, 32, 200, 200);
        m_regionB = QRegion(0, 0, 400, 48) + QRegion(80, 48, 240, 180);

        // Give m_blurWindow 32 direct QObject children to model a real Qt Quick
        // window where findChild() scans child objects before reaching WindowBlur.
        m_blurWindow = std::make_unique<QWindow>();
        for (int i = 0; i < 32; ++i) {
            new QObject(m_blurWindow.get());
        }
        BackgroundEffect::instance()->setBlurRegion(m_blurWindow.get(), m_regionA);
        QCOMPARE(BackgroundEffect::instance()->blurRegion(m_blurWindow.get()), m_regionA);

        m_layerWindows.reserve(32);
        for (int i = 0; i < 32; ++i) {
            auto win = std::make_unique<QWindow>();
            QVERIFY(LayerSurface::get(win.get()) != nullptr);
            m_layerWindows.push_back(std::move(win));
        }
    }

    void backgroundEffect_blurRegion_32children()
    {
        BackgroundEffect* effect = BackgroundEffect::instance();
        qint64 totalRects = 0;
        QBENCHMARK {
            totalRects += effect->blurRegion(m_blurWindow.get()).rectCount();
        }
        QVERIFY(totalRects > 0);
    }

    void backgroundEffect_setBlurRegion_sameRegion()
    {
        BackgroundEffect* effect = BackgroundEffect::instance();
        effect->setBlurRegion(m_blurWindow.get(), m_regionA);
        QBENCHMARK {
            effect->setBlurRegion(m_blurWindow.get(), m_regionA);
        }
        QCOMPARE(effect->blurRegion(m_blurWindow.get()), m_regionA);
    }

    void backgroundEffect_setBlurRegion_toggle()
    {
        BackgroundEffect* effect = BackgroundEffect::instance();
        bool flip = false;
        QBENCHMARK {
            effect->setBlurRegion(m_blurWindow.get(), flip ? m_regionA : m_regionB);
            flip = !flip;
        }
        QVERIFY(!effect->blurRegion(m_blurWindow.get()).isEmpty());
    }

    void compositorLost_addRemove_64()
    {
        std::vector<CompositorLostCookie> cookies(64);
        QBENCHMARK {
            for (std::size_t i = 0; i < cookies.size(); ++i) {
                cookies[i] = addCompositorLostCallback([]() { });
            }
            for (std::size_t i = 0; i < cookies.size(); ++i) {
                removeCompositorLostCallback(cookies[i]);
            }
        }
        QVERIFY(cookies.back() != 0);
    }

    void layerSurface_find_32()
    {
        QWindow* target = m_layerWindows[16].get();
        qint64 hits = 0;
        QBENCHMARK {
            if (LayerSurface::find(target) != nullptr) {
                ++hits;
            }
        }
        QVERIFY(hits > 0);
    }
};

QTEST_MAIN(TestWaylandBenchmark)
#include "test_wayland_benchmark.moc"
