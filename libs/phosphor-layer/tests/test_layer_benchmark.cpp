// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorLayer/PhosphorLayer.h>
#include <PhosphorLayer/defaults/XdgToplevelTransport.h>

#include "mocks/mockscreenprovider.h"
#include "mocks/mocktransport.h"
#include "mocks/testroles.h"

#include <QCoreApplication>
#include <QQuickItem>
#include <QTest>

#include <memory>
#include <vector>

using namespace PhosphorLayer;
using PhosphorLayer::Testing::MockScreenProvider;
using PhosphorLayer::Testing::MockTransport;

class TestLayerBenchmark : public QObject
{
    Q_OBJECT

private:
    static SurfaceConfig makeConfig(QScreen* s)
    {
        SurfaceConfig c;
        c.role = Testing::makeToastTopRightRole();
        c.contentItem = std::make_unique<QQuickItem>();
        c.screen = s;
        c.debugName = QStringLiteral("bench");
        return c;
    }

    MockTransport m_transport;
    MockScreenProvider m_screens;
    std::unique_ptr<SurfaceFactory> m_factory;
    std::unique_ptr<ScreenSurfaceRegistry<>> m_registry;

private Q_SLOTS:
    void initTestCase()
    {
        m_factory = std::make_unique<SurfaceFactory>(Testing::makeDeps(&m_transport, &m_screens));
        m_registry = std::make_unique<ScreenSurfaceRegistry<>>(m_factory.get(), &m_screens);
        const auto built = m_registry->createForAllScreens([this](QScreen* screen) {
            return m_factory->create(makeConfig(screen));
        });
        QVERIFY(!built.isEmpty());
    }

    void cleanupTestCase()
    {
        m_registry.reset();
        m_factory.reset();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    }

    void screenSurfaceRegistry_surfaces()
    {
        qint64 count = 0;
        QBENCHMARK {
            count += m_registry->surfaces().size();
        }
        QVERIFY(count > 0);
    }

    void screenSurfaceRegistry_surfaceForScreen()
    {
        const QList<QScreen*> screens = m_screens.screens();
        QScreen* target = screens.last();
        qint64 hits = 0;
        QBENCHMARK {
            if (m_registry->surfaceForScreen(target) != nullptr) {
                ++hits;
            }
        }
        QVERIFY(hits > 0);
    }

    void screenSurfaceRegistry_syncToScreens_noop()
    {
        const auto builder = [this](QScreen* screen) {
            return m_factory->create(makeConfig(screen));
        };
        QBENCHMARK {
            m_registry->syncToScreens(builder);
        }
        QCOMPARE(m_registry->surfaces().size(), m_screens.screens().size());
    }

    void topologyCoordinator_attachDetach_64()
    {
        TopologyCoordinator coord(&m_screens, &m_transport, {0, false});
        std::vector<TopologyCoordinator::CallbackId> ids(64);
        QBENCHMARK {
            for (std::size_t i = 0; i < ids.size(); ++i) {
                ids[i] = coord.attachSyncCallback([]() { });
            }
            for (std::size_t i = 0; i < ids.size(); ++i) {
                coord.detachSyncCallback(ids[i]);
            }
        }
        QVERIFY(ids.back() != 0);
    }

    void topologyCoordinator_fireSync_64()
    {
        TopologyCoordinator coord(&m_screens, &m_transport, {0, false});
        qint64 fired = 0;
        for (int i = 0; i < 64; ++i) {
            coord.attachSyncCallback([&fired]() {
                ++fired;
            });
        }
        QBENCHMARK {
            m_screens.emitScreensChanged();
            QCoreApplication::processEvents();
        }
        QVERIFY(fired > 0);
    }

    void compositorLostBroadcaster_addRemove_64()
    {
        XdgToplevelTransport transport;
        std::vector<ILayerShellTransport::CompositorLostCookie> cookies(64);
        QBENCHMARK {
            for (std::size_t i = 0; i < cookies.size(); ++i) {
                cookies[i] = transport.addCompositorLostCallback([]() { });
            }
            for (std::size_t i = 0; i < cookies.size(); ++i) {
                transport.removeCompositorLostCallback(cookies[i]);
            }
        }
        QVERIFY(cookies.back() != 0);
    }
};

QTEST_MAIN(TestLayerBenchmark)
#include "test_layer_benchmark.moc"
