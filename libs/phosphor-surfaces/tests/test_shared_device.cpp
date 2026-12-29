// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

// SurfaceManagerConfig::shareGraphicsDevice: the windows of one manager render
// through one QRhi. The test runs with the basic render loop and the Null
// graphics API (main() below and the test environment in CMakeLists.txt), so
// it needs no GPU and still renders real frames.

#include <PhosphorSurfaces/SurfaceManager.h>

#include <PhosphorLayer/Surface.h>
#include <PhosphorLayer/SurfaceFactory.h>

#include "mocks/mockscreenprovider.h"
#include "mocks/mocktransport.h"
#include "mocks/testroles.h"

#include <QExposeEvent>
#include <QFile>
#include <QGuiApplication>
#include <QPlatformSurfaceEvent>
#include <QPointer>
#include <QQuickGraphicsDevice>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSGRendererInterface>
#include <QSignalSpy>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>

#include <memory>
#include <thread>

using PhosphorLayer::Surface;
using PhosphorLayer::SurfaceConfig;
using PhosphorLayer::SurfaceFactory;
using PhosphorLayer::Testing::MockScreenProvider;
using PhosphorLayer::Testing::MockTransport;
using PhosphorSurfaces::SurfaceManager;
using PhosphorSurfaces::SurfaceManagerConfig;

class TestSharedDevice : public QObject
{
    Q_OBJECT

private:
    static SurfaceConfig buildConfig(QScreen* screen, const QString& name)
    {
        SurfaceConfig cfg;
        cfg.role = PhosphorLayer::Testing::makeHudRole(name);
        cfg.contentItem = std::make_unique<QQuickItem>();
        cfg.screen = screen;
        cfg.debugName = name;
        return cfg;
    }

    static QRhi* createNullRhi()
    {
        QRhiNullInitParams params;
        return QRhi::create(QRhi::Null, &params);
    }

    static SurfaceManagerConfig makeFastRecoveryConfig(SurfaceFactory* factory, int maxAttempts = 5)
    {
        SurfaceManagerConfig config;
        config.surfaceFactory = factory;
        config.shareGraphicsDevice = true;
        config.deviceLossMaxAttempts = maxAttempts;
        config.deviceLossInitialBackoffMs = 15;
        config.deviceLossMaxBackoffMs = 60;
        return config;
    }

    // Show two surfaces of one manager and wait until both windows have
    // rendered, so each one has the QRhi it renders through.
    static std::pair<QQuickWindow*, QQuickWindow*> showTwo(SurfaceManager& manager, MockScreenProvider& screens)
    {
        Surface* a = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("shared-a")));
        Surface* b = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("shared-b")));
        if (!a || !b) {
            return {nullptr, nullptr};
        }
        a->show();
        b->show();
        return {a->window(), b->window()};
    }

private Q_SLOTS:
    void cleanup()
    {
        // Drain deferred deletes from surfaces destroyed when SurfaceManager
        // leaves scope, plus the atlas manager deleteLater() that ~QQuickWindow
        // posts on the next turn.
        for (int i = 0; i < 4; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        }
    }

    void windowsShareOneQRhi()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManagerConfig config;
        config.surfaceFactory = &factory;
        config.shareGraphicsDevice = true;
        SurfaceManager manager(std::move(config));

        auto [first, second] = showTwo(manager, screens);
        QVERIFY(first);
        QVERIFY(second);
        QTRY_VERIFY(first->rhi() != nullptr);
        QTRY_VERIFY(second->rhi() != nullptr);
        QVERIFY(manager.sharedRhi() != nullptr);
        QCOMPARE(first->rhi(), manager.sharedRhi());
        QCOMPARE(second->rhi(), manager.sharedRhi());
    }

    void windowsGetTheirOwnQRhiByDefault()
    {
        // The premise of the option: without it, Qt Quick gives each window a
        // QRhi of its own, also with the basic render loop.
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManagerConfig config;
        config.surfaceFactory = &factory;
        SurfaceManager manager(std::move(config));

        auto [first, second] = showTwo(manager, screens);
        QVERIFY(first);
        QVERIFY(second);
        QTRY_VERIFY(first->rhi() != nullptr);
        QTRY_VERIFY(second->rhi() != nullptr);
        QCOMPARE(manager.sharedRhi(), nullptr);
        QVERIFY(first->rhi() != second->rhi());
    }

    void everyRenderedFrameOfASharedWindowIsPresented()
    {
        // An expose renders at once and uses up an update that Qt Quick asked
        // for just before. Without the guard, that update's UpdateRequest then
        // renders a frame that is not presented, which desynchronizes the
        // frame slots of a QRhi shared by several swapchains.
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManagerConfig config;
        config.surfaceFactory = &factory;
        config.shareGraphicsDevice = true;
        SurfaceManager manager(std::move(config));
        auto [window, other] = showTwo(manager, screens);
        QVERIFY(window);
        QVERIFY(other);
        QSignalSpy swapped(window, &QQuickWindow::frameSwapped);
        QTRY_VERIFY(swapped.count() > 0);
        QTest::qWait(50);

        QSignalSpy rendered(window, &QQuickWindow::afterRendering);
        swapped.clear();
        // An update is asked for, and an expose arrives before its UpdateRequest.
        window->update();
        QExposeEvent expose(QRegion(QRect(QPoint(), window->size())));
        QCoreApplication::sendEvent(window, &expose);
        QTest::qWait(200);

        QVERIFY(rendered.count() > 0);
        QCOMPARE(swapped.count(), rendered.count());
    }

    void sharingNeedsTheBasicRenderLoop()
    {
        // One QRhi must stay on one thread, so another render loop gets no
        // shared device. The environment variable is read when the manager
        // creates the device, so a change here is seen.
        const QByteArray saved = qgetenv("QSG_RENDER_LOOP");
        qputenv("QSG_RENDER_LOOP", "threaded");
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManagerConfig config;
        config.surfaceFactory = &factory;
        config.shareGraphicsDevice = true;
        SurfaceManager manager(std::move(config));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("shareGraphicsDevice needs")));
        Surface* surface = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("unshared")));
        qputenv("QSG_RENDER_LOOP", saved);
        QVERIFY(surface);
        QCOMPARE(manager.sharedRhi(), nullptr);
    }

    void deviceLossOrderTeardownAndRebind()
    {
        // Verify strict ordering: sharedGraphicsDeviceAboutToReset (while old
        // QRhi is still alive) -> old QRhi teardown -> new QRhi creation ->
        // sharedGraphicsDeviceRecreated -> surviving windows render on new QRhi.
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManager manager(makeFastRecoveryConfig(&factory));

        auto events = std::make_shared<QStringList>();
        QRhi* firstRhi = nullptr;
        QRhi* secondRhi = nullptr;
        int factoryCalls = 0;

        manager.setSharedRhiFactory([&]() -> QRhi* {
            ++factoryCalls;
            QRhi* rhi = createNullRhi();
            if (factoryCalls == 1) {
                firstRhi = rhi;
                events->append(QStringLiteral("create-1"));
                rhi->addCleanupCallback([events](QRhi*) {
                    events->append(QStringLiteral("destroy-1"));
                });
            } else {
                secondRhi = rhi;
                events->append(QStringLiteral("create-2"));
            }
            return rhi;
        });

        // Create two warmed-up surfaces (not yet rendered, matching the state
        // after handleDeviceLoss() clears window->rhi() to nullptr).
        Surface* a = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("order-a")));
        Surface* b = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("order-b")));
        QVERIFY(a);
        QVERIFY(b);
        QCOMPARE(manager.sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Ready);
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 1u);
        QCOMPARE(manager.sharedRhi(), firstRhi);

        connect(&manager, &SurfaceManager::sharedGraphicsDeviceAboutToReset, this, [&]() {
            events->append(QStringLiteral("aboutToReset"));
            // Old QRhi is still accessible during aboutToReset so host caches
            // can release child GPU objects before teardown.
            QCOMPARE(manager.sharedRhi(), firstRhi);
            QCOMPARE(manager.sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Recovering);
        });
        connect(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated, this, [&]() {
            events->append(QStringLiteral("recreated"));
            QCOMPARE(manager.sharedRhi(), secondRhi);
            QCOMPARE(manager.sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Ready);
            QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 2u);
        });

        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);
        manager.notifyGraphicsDeviceLost();
        QTRY_COMPARE(recreatedSpy.count(), 1);

        const QStringList expected = {
            QStringLiteral("create-1"), QStringLiteral("aboutToReset"), QStringLiteral("destroy-1"),
            QStringLiteral("create-2"), QStringLiteral("recreated"),
        };
        QCOMPARE(*events, expected);
        QVERIFY(secondRhi != nullptr);
        QCOMPARE(manager.sharedRhi(), secondRhi);

        // Showing both surfaces after recovery renders them on the new QRhi.
        a->show();
        b->show();
        QTRY_COMPARE(a->window()->rhi(), secondRhi);
        QTRY_COMPARE(b->window()->rhi(), secondRhi);
    }

    void sceneGraphErrorTriggersDeviceLossRecovery()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManager manager(makeFastRecoveryConfig(&factory));

        Surface* surface = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("sg-err")));
        QVERIFY(surface);
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 1u);

        QSignalSpy aboutToResetSpy(&manager, &SurfaceManager::sharedGraphicsDeviceAboutToReset);
        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);

        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("Scene graph error")));
        Q_EMIT surface->window()->sceneGraphError(QQuickWindow::ContextNotAvailable,
                                                  QStringLiteral("simulated context loss"));

        QTRY_COMPARE(recreatedSpy.count(), 1);
        QCOMPARE(aboutToResetSpy.count(), 1);
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 2u);
        QCOMPARE(manager.sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Ready);

        surface->show();
        QTRY_COMPARE(surface->window()->rhi(), manager.sharedRhi());
    }

    void renderedWindowsRestoreVisibilityAndTeardownWithoutUaf()
    {
        // Calling w->destroy() during device-loss teardown destroys the
        // platform surface so QSGGuiThreadRenderLoop releases the swapchain.
        // Under QRhi::Null, Qt's render loop never hits FrameOpDeviceLost on
        // its own, so QSGGuiThreadRenderLoop keeps window->rhi() pointing at
        // the old QRhi until ~QQuickWindow(). SharedWindowGuard::m_retiredRhis
        // must keep the old QRhi alive until the windows are destroyed, while
        // restoring visibility and updating graphicsDevice cleanly without UAF.
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManager manager(makeFastRecoveryConfig(&factory));

        auto firstDestroyed = std::make_shared<bool>(false);
        int factoryCalls = 0;
        manager.setSharedRhiFactory([&]() -> QRhi* {
            ++factoryCalls;
            QRhi* rhi = createNullRhi();
            if (factoryCalls == 1) {
                rhi->addCleanupCallback([firstDestroyed](QRhi*) {
                    *firstDestroyed = true;
                });
            }
            return rhi;
        });

        struct SurfaceDestroyCounter : public QObject
        {
            int destroyedCount = 0;
            bool eventFilter(QObject* watched, QEvent* event) override
            {
                if (event->type() == QEvent::PlatformSurface) {
                    const auto* pse = static_cast<QPlatformSurfaceEvent*>(event);
                    if (pse->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed) {
                        ++destroyedCount;
                    }
                }
                return QObject::eventFilter(watched, event);
            }
        };

        Surface* a = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("rendered-a")));
        Surface* b = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("rendered-b")));
        QVERIFY(a);
        QVERIFY(b);
        a->show();
        b->show();
        QTRY_VERIFY(a->window()->rhi() != nullptr);
        QTRY_VERIFY(b->window()->rhi() != nullptr);
        QRhi* const firstRhi = manager.sharedRhi();
        QCOMPARE(a->window()->rhi(), firstRhi);
        QCOMPARE(b->window()->rhi(), firstRhi);

        SurfaceDestroyCounter counterA;
        SurfaceDestroyCounter counterB;
        a->window()->installEventFilter(&counterA);
        b->window()->installEventFilter(&counterB);

        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);
        manager.notifyGraphicsDeviceLost();
        QTRY_COMPARE(recreatedSpy.count(), 1);

        // Both windows tore down their platform surfaces and swapchains during
        // recovery and then restored visibility cleanly.
        QCOMPARE(counterA.destroyedCount, 1);
        QCOMPARE(counterB.destroyedCount, 1);
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 2u);
        QVERIFY(manager.sharedRhi() != nullptr);
        QVERIFY(manager.sharedRhi() != firstRhi);
        QVERIFY(a->window()->isVisible());
        QVERIFY(b->window()->isVisible());
        QVERIFY(!a->window()->graphicsDevice().isNull());
        QVERIFY(!b->window()->graphicsDevice().isNull());

        // New surface created after recovery uses the recreated QRhi.
        Surface* c = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("rendered-c")));
        QVERIFY(c);
        c->show();
        QTRY_COMPARE(c->window()->rhi(), manager.sharedRhi());

        // Destroying the old windows releases the retired old QRhi cleanly.
        delete a;
        delete b;
        manager.drainDeferredDeletes();
        QVERIFY(*firstDestroyed);
    }

    void duplicateReentrantAndStaleGenerationNotificationsIgnored()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManager manager(makeFastRecoveryConfig(&factory));

        int factoryCalls = 0;
        manager.setSharedRhiFactory([&]() -> QRhi* {
            ++factoryCalls;
            // Fail the first recovery attempt so we stay in Recovering during
            // backoff and can test duplicate calls mid-backoff.
            if (factoryCalls == 2) {
                return nullptr;
            }
            return createNullRhi();
        });

        Surface* s = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("dedup")));
        QVERIFY(s);
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 1u);

        QSignalSpy aboutToResetSpy(&manager, &SurfaceManager::sharedGraphicsDeviceAboutToReset);
        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);

        // Re-entrant notification inside aboutToReset must be ignored.
        connect(&manager, &SurfaceManager::sharedGraphicsDeviceAboutToReset, this, [&]() {
            manager.notifyGraphicsDeviceLost();
            manager.notifyGraphicsDeviceLost(1);
        });

        // Stale future/wrong generation before loss is ignored.
        manager.notifyGraphicsDeviceLost(99);
        QCoreApplication::processEvents();
        QCOMPARE(aboutToResetSpy.count(), 0);

        // Burst of duplicate notifications for generation 1 collapses to one.
        manager.notifyGraphicsDeviceLost(1);
        manager.notifyGraphicsDeviceLost(1);
        manager.notifyGraphicsDeviceLost(0);

        QTRY_COMPARE(aboutToResetSpy.count(), 1);
        QCOMPARE(manager.sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Recovering);

        // Notifications while mid-backoff are ignored.
        manager.notifyGraphicsDeviceLost();
        manager.notifyGraphicsDeviceLost(1);

        QTRY_COMPARE(recreatedSpy.count(), 1);
        QCOMPARE(aboutToResetSpy.count(), 1);
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 2u);
        QCOMPARE(factoryCalls, 3); // initial + 1 failed attempt + 1 succeeded attempt

        // Stale notification for generation 1 after moving to generation 2 is ignored.
        manager.notifyGraphicsDeviceLost(1);
        QCoreApplication::processEvents();
        QTest::qWait(40);
        QCOMPARE(aboutToResetSpy.count(), 1);
        QCOMPARE(recreatedSpy.count(), 1);
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 2u);
    }

    void crossThreadNotificationMarshalsToManagerThread()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManager manager(makeFastRecoveryConfig(&factory));

        Surface* s = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("worker-notify")));
        QVERIFY(s);
        const quint64 gen1 = manager.sharedGraphicsDeviceGeneration();
        QCOMPARE(gen1, 1u);

        QThread* resetSignalThread = nullptr;
        QThread* recreatedSignalThread = nullptr;
        connect(&manager, &SurfaceManager::sharedGraphicsDeviceAboutToReset, this, [&]() {
            resetSignalThread = QThread::currentThread();
        });
        connect(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated, this, [&]() {
            recreatedSignalThread = QThread::currentThread();
        });

        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);
        std::thread worker([&manager, gen1]() {
            manager.notifyGraphicsDeviceLost(gen1);
        });
        worker.join();

        QTRY_COMPARE(recreatedSpy.count(), 1);
        QCOMPARE(resetSignalThread, manager.thread());
        QCOMPARE(recreatedSignalThread, manager.thread());
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 2u);
    }

    void boundedBackoffRecoversOnLaterAttempt()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManager manager(makeFastRecoveryConfig(&factory, /*maxAttempts*/ 4));

        int recoveryAttempts = 0;
        bool initialCreated = false;
        manager.setSharedRhiFactory([&]() -> QRhi* {
            if (!initialCreated) {
                initialCreated = true;
                return createNullRhi();
            }
            ++recoveryAttempts;
            if (recoveryAttempts < 3) {
                return nullptr;
            }
            return createNullRhi();
        });

        Surface* s = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("backoff-ok")));
        QVERIFY(s);
        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);
        QSignalSpy failedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecoveryFailed);

        manager.notifyGraphicsDeviceLost();
        QTRY_VERIFY(manager.sharedGraphicsDeviceState() == SurfaceManager::SharedGraphicsDeviceState::Recovering
                    || recreatedSpy.count() == 1);
        QTRY_COMPARE(recreatedSpy.count(), 1);

        QCOMPARE(recoveryAttempts, 3);
        QCOMPARE(failedSpy.count(), 0);
        QCOMPARE(manager.sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Ready);
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 2u);
        QVERIFY(manager.sharedRhi() != nullptr);
    }

    void recoveryFailsPermanentlyWhenRetriesExhausted()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManager manager(makeFastRecoveryConfig(&factory, /*maxAttempts*/ 3));

        int recoveryAttempts = 0;
        bool initialCreated = false;
        manager.setSharedRhiFactory([&]() -> QRhi* {
            if (!initialCreated) {
                initialCreated = true;
                return createNullRhi();
            }
            ++recoveryAttempts;
            return nullptr;
        });

        Surface* s = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("backoff-fail")));
        QVERIFY(s);
        QSignalSpy aboutToResetSpy(&manager, &SurfaceManager::sharedGraphicsDeviceAboutToReset);
        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);
        QSignalSpy failedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecoveryFailed);

        manager.notifyGraphicsDeviceLost();
        QTRY_COMPARE(failedSpy.count(), 1);

        QCOMPARE(aboutToResetSpy.count(), 1);
        QCOMPARE(recreatedSpy.count(), 0);
        QCOMPARE(recoveryAttempts, 3);
        QCOMPARE(manager.sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Failed);
        QCOMPARE(manager.sharedRhi(), nullptr);

        // No infinite loop: wait past backoff and notify again; nothing retries.
        manager.notifyGraphicsDeviceLost();
        QTest::qWait(80);
        QCOMPARE(recoveryAttempts, 3);
        QCOMPARE(failedSpy.count(), 1);
    }

    void zeroMaxAttemptsFailsImmediately()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManager manager(makeFastRecoveryConfig(&factory, /*maxAttempts*/ 0));

        int factoryCalls = 0;
        manager.setSharedRhiFactory([&]() -> QRhi* {
            ++factoryCalls;
            return createNullRhi();
        });

        Surface* s = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("zero-attempts")));
        QVERIFY(s);
        QCOMPARE(factoryCalls, 1);

        QSignalSpy failedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecoveryFailed);
        manager.notifyGraphicsDeviceLost();
        QTRY_COMPARE(failedSpy.count(), 1);

        QCOMPARE(factoryCalls, 1);
        QCOMPARE(manager.sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Failed);
        QCOMPARE(manager.sharedRhi(), nullptr);
    }

    void windowsCreatedAndDestroyedMidBackoffRebindCleanly()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManagerConfig config = makeFastRecoveryConfig(&factory, /*maxAttempts*/ 4);
        config.deviceLossInitialBackoffMs = 60;
        config.deviceLossMaxBackoffMs = 120;
        SurfaceManager manager(std::move(config));

        int recoveryAttempts = 0;
        bool initialCreated = false;
        manager.setSharedRhiFactory([&]() -> QRhi* {
            if (!initialCreated) {
                initialCreated = true;
                return createNullRhi();
            }
            ++recoveryAttempts;
            if (recoveryAttempts == 1) {
                return nullptr; // enter backoff
            }
            return createNullRhi();
        });

        Surface* doomed = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("doomed")));
        Surface* survivor = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("survivor")));
        QVERIFY(doomed);
        QVERIFY(survivor);

        QSignalSpy aboutToResetSpy(&manager, &SurfaceManager::sharedGraphicsDeviceAboutToReset);
        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);

        manager.notifyGraphicsDeviceLost();
        QTRY_COMPARE(aboutToResetSpy.count(), 1);
        QCOMPARE(manager.sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Recovering);
        QCOMPARE(manager.sharedRhi(), nullptr);

        // Destroy one surface mid-backoff.
        delete doomed;
        manager.drainDeferredDeletes();

        // Create and show a brand-new surface mid-backoff. It must not create a
        // rogue private QRhi while suspended, and must render on the recreated
        // shared QRhi once recovery completes.
        Surface* midBackoff = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("mid-backoff")));
        QVERIFY(midBackoff);
        midBackoff->show();
        QCoreApplication::processEvents();
        QCOMPARE(midBackoff->window()->rhi(), nullptr);

        // Wait for recovery to succeed on attempt 2.
        QTRY_COMPARE(recreatedSpy.count(), 1);
        QRhi* const newRhi = manager.sharedRhi();
        QVERIFY(newRhi != nullptr);
        QCOMPARE(manager.sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Ready);

        // Both the mid-backoff shown surface and the surviving surface bind to
        // the recreated shared QRhi.
        QTRY_COMPARE(midBackoff->window()->rhi(), newRhi);
        survivor->show();
        QTRY_COMPARE(survivor->window()->rhi(), newRhi);
    }

    void destroyingManagerWhileRecoveryTimerArmedIsSafe()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManagerConfig config = makeFastRecoveryConfig(&factory, /*maxAttempts*/ 5);
        config.deviceLossInitialBackoffMs = 30;
        config.deviceLossMaxBackoffMs = 60;

        auto manager = std::make_unique<SurfaceManager>(std::move(config));
        int factoryCalls = 0;
        manager->setSharedRhiFactory([&]() -> QRhi* {
            ++factoryCalls;
            return (factoryCalls == 1) ? createNullRhi() : nullptr;
        });

        Surface* s = manager->createSurface(buildConfig(screens.primary(), QStringLiteral("dtor-backoff")));
        QVERIFY(s);

        QSignalSpy aboutToResetSpy(manager.get(), &SurfaceManager::sharedGraphicsDeviceAboutToReset);
        manager->notifyGraphicsDeviceLost();
        QTRY_COMPARE(aboutToResetSpy.count(), 1);
        QCOMPARE(manager->sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Recovering);

        // Destroy the manager while the backoff timer is armed.
        manager.reset();

        // Let the event loop run past the armed timer interval; factory must
        // never be called again and nothing may crash.
        const int callsAtDestroy = factoryCalls;
        QTest::qWait(100);
        QCOMPARE(factoryCalls, callsAtDestroy);
    }

    void multipleSequentialDeviceLossRecoveriesSucceed()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManager manager(makeFastRecoveryConfig(&factory));

        Surface* s = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("multi-reset")));
        QVERIFY(s);
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 1u);

        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);

        manager.notifyGraphicsDeviceLost();
        QTRY_COMPARE(recreatedSpy.count(), 1);
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 2u);

        manager.notifyGraphicsDeviceLost();
        QTRY_COMPARE(recreatedSpy.count(), 2);
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 3u);

        s->show();
        QTRY_COMPARE(s->window()->rhi(), manager.sharedRhi());
    }

    void windowsStaySuspendedAfterRecoveryFailed()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        auto manager = std::make_unique<SurfaceManager>(makeFastRecoveryConfig(&factory, /*maxAttempts*/ 1));

        int factoryCalls = 0;
        manager->setSharedRhiFactory([&]() -> QRhi* {
            ++factoryCalls;
            return (factoryCalls == 1) ? createNullRhi() : nullptr;
        });

        // One unrendered surface (matching post-handleDeviceLoss() state where
        // window->rhi() is nullptr) and one already-rendered surface.
        Surface* unrenderedExisting =
            manager->createSurface(buildConfig(screens.primary(), QStringLiteral("failed-unrendered")));
        Surface* renderedExisting =
            manager->createSurface(buildConfig(screens.primary(), QStringLiteral("failed-rendered")));
        QVERIFY(unrenderedExisting);
        QVERIFY(renderedExisting);
        renderedExisting->show();
        QTRY_VERIFY(renderedExisting->window()->rhi() != nullptr);
        QRhi* const firstRhi = manager->sharedRhi();
        QCOMPARE(renderedExisting->window()->rhi(), firstRhi);

        QSignalSpy failedSpy(manager.get(), &SurfaceManager::sharedGraphicsDeviceRecoveryFailed);
        manager->notifyGraphicsDeviceLost();
        QTRY_COMPARE(failedSpy.count(), 1);
        QCOMPARE(manager->sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Failed);
        QCOMPARE(manager->sharedRhi(), nullptr);
        QCOMPARE(unrenderedExisting->window()->rhi(), nullptr);

        // Showing the existing unrendered window after Failed must stay
        // suspended and must not allocate an unshared private QRhi.
        unrenderedExisting->show();
        QExposeEvent unrenderedExpose(QRegion(QRect(QPoint(), unrenderedExisting->window()->size())));
        QCoreApplication::sendEvent(unrenderedExisting->window(), &unrenderedExpose);
        unrenderedExisting->window()->update();

        // Showing the already-rendered window after Failed must not allocate a
        // new private QRhi either.
        renderedExisting->window()->show();
        QExposeEvent renderedExpose(QRegion(QRect(QPoint(), renderedExisting->window()->size())));
        QCoreApplication::sendEvent(renderedExisting->window(), &renderedExpose);
        renderedExisting->window()->update();

        // Creating and showing a brand-new surface after Failed must also stay
        // suspended and must not allocate a private QRhi.
        Surface* afterFail = manager->createSurface(buildConfig(screens.primary(), QStringLiteral("failed-new")));
        QVERIFY(afterFail);
        QVERIFY(afterFail->window()->graphicsDevice().isNull());
        afterFail->show();
        QExposeEvent newExpose(QRegion(QRect(QPoint(), afterFail->window()->size())));
        QCoreApplication::sendEvent(afterFail->window(), &newExpose);
        afterFail->window()->update();

        QTest::qWait(40);
        QCOMPARE(unrenderedExisting->window()->rhi(), nullptr);
        QCOMPARE(renderedExisting->window()->rhi(), firstRhi);
        QCOMPARE(afterFail->window()->rhi(), nullptr);

        // Destroying the manager while in Failed keeps guards suspended during
        // drainDeferredDeletes() so no private QRhi spins up during teardown.
        QPointer<QQuickWindow> unrenderedWin = unrenderedExisting->window();
        QPointer<QQuickWindow> afterFailWin = afterFail->window();
        manager.reset();
        QCoreApplication::processEvents();
        if (unrenderedWin) {
            QCOMPARE(unrenderedWin->rhi(), nullptr);
        }
        if (afterFailWin) {
            QCOMPARE(afterFailWin->rhi(), nullptr);
        }
    }

    void surfaceDestroyedInAboutToResetIsSkippedDuringSyncRecovery()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManager manager(makeFastRecoveryConfig(&factory));

        auto firstDestroyed = std::make_shared<bool>(false);
        bool firstDestroyedBeforeSecondCreate = false;
        int factoryCalls = 0;
        manager.setSharedRhiFactory([&]() -> QRhi* {
            ++factoryCalls;
            if (factoryCalls == 2) {
                firstDestroyedBeforeSecondCreate = *firstDestroyed;
            }
            QRhi* rhi = createNullRhi();
            if (factoryCalls == 1) {
                rhi->addCleanupCallback([firstDestroyed](QRhi*) {
                    *firstDestroyed = true;
                });
            }
            return rhi;
        });

        // Unrendered surfaces (matching post-handleDeviceLoss() state where
        // window->rhi() is nullptr): destroying doomed inside aboutToReset
        // leaves its QQuickWindow alive awaiting DeferredDelete, yet oldRhi
        // must still detach before create-2 and sync recovery must skip it.
        Surface* doomed = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("orphan-doomed")));
        Surface* survivor = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("orphan-survivor")));
        QVERIFY(doomed);
        QVERIFY(survivor);

        QPointer<QQuickWindow> doomedWindow = doomed->window();
        QVERIFY(doomedWindow);

        connect(&manager, &SurfaceManager::sharedGraphicsDeviceAboutToReset, this, [&]() {
            delete doomed;
            doomed = nullptr;
        });

        bool orphanCheckedAtRecreated = false;
        bool orphanVisibleAtRecreated = true;
        bool orphanGraphicsDeviceNullAtRecreated = false;
        QRhi* orphanRhiAtRecreated = nullptr;
        connect(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated, this, [&]() {
            orphanCheckedAtRecreated = true;
            if (doomedWindow) {
                orphanVisibleAtRecreated = doomedWindow->isVisible();
                orphanGraphicsDeviceNullAtRecreated = doomedWindow->graphicsDevice().isNull();
                orphanRhiAtRecreated = doomedWindow->rhi();
            } else {
                orphanVisibleAtRecreated = false;
                orphanGraphicsDeviceNullAtRecreated = true;
                orphanRhiAtRecreated = nullptr;
            }
        });

        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);
        manager.notifyGraphicsDeviceLost();
        QTRY_COMPARE(recreatedSpy.count(), 1);

        QVERIFY(firstDestroyedBeforeSecondCreate);
        QVERIFY(*firstDestroyed);
        QVERIFY(orphanCheckedAtRecreated);
        QVERIFY(!orphanVisibleAtRecreated);
        QVERIFY(orphanGraphicsDeviceNullAtRecreated);
        QCOMPARE(orphanRhiAtRecreated, nullptr);

        survivor->show();
        QTRY_COMPARE(survivor->window()->rhi(), manager.sharedRhi());

        manager.drainDeferredDeletes();
        QVERIFY(!doomedWindow);
    }

    void renderedSurfaceDestroyedInAboutToResetIsNotShownOnSyncRecovery()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManager manager(makeFastRecoveryConfig(&factory));

        Surface* doomed = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("orphan-vis-doomed")));
        Surface* survivor =
            manager.createSurface(buildConfig(screens.primary(), QStringLiteral("orphan-vis-survivor")));
        QVERIFY(doomed);
        QVERIFY(survivor);
        doomed->show();
        survivor->show();
        QTRY_VERIFY(doomed->window()->rhi() != nullptr);
        QTRY_VERIFY(survivor->window()->rhi() != nullptr);

        QPointer<QQuickWindow> doomedWindow = doomed->window();
        QVERIFY(doomedWindow);

        connect(&manager, &SurfaceManager::sharedGraphicsDeviceAboutToReset, this, [&]() {
            delete doomed;
            doomed = nullptr;
        });

        bool orphanCheckedAtRecreated = false;
        bool orphanVisibleAtRecreated = true;
        bool orphanGraphicsDeviceNullAtRecreated = false;
        connect(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated, this, [&]() {
            orphanCheckedAtRecreated = true;
            if (doomedWindow) {
                orphanVisibleAtRecreated = doomedWindow->isVisible();
                orphanGraphicsDeviceNullAtRecreated = doomedWindow->graphicsDevice().isNull();
            } else {
                orphanVisibleAtRecreated = false;
                orphanGraphicsDeviceNullAtRecreated = true;
            }
        });

        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);
        manager.notifyGraphicsDeviceLost();
        QTRY_COMPARE(recreatedSpy.count(), 1);

        QVERIFY(orphanCheckedAtRecreated);
        QVERIFY(!orphanVisibleAtRecreated);
        QVERIFY(orphanGraphicsDeviceNullAtRecreated);
        QVERIFY(survivor->window()->isVisible());

        manager.drainDeferredDeletes();
        QVERIFY(!doomedWindow);
    }

    void externalLossWithPipelineCachePathTearsDownCleanly()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString cachePath = tempDir.filePath(QStringLiteral("cache/shared-rhi.bin"));

        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManagerConfig config = makeFastRecoveryConfig(&factory);
        config.pipelineCachePath = cachePath;
        SurfaceManager manager(std::move(config));

        Surface* s = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("cache-loss")));
        QVERIFY(s);
        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 1u);

        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);
        manager.notifyGraphicsDeviceLost();
        QTRY_COMPARE(recreatedSpy.count(), 1);

        QCOMPARE(manager.sharedGraphicsDeviceGeneration(), 2u);
        QVERIFY(!QFile::exists(cachePath));
    }

    void initialBackoffClampedToMaxBackoff()
    {
        MockTransport transport;
        MockScreenProvider screens;
        SurfaceFactory factory(PhosphorLayer::Testing::makeDeps(&transport, &screens));
        SurfaceManagerConfig config = makeFastRecoveryConfig(&factory, /*maxAttempts*/ 3);
        config.deviceLossInitialBackoffMs = 5000;
        config.deviceLossMaxBackoffMs = 15;
        SurfaceManager manager(std::move(config));

        int recoveryAttempts = 0;
        bool initialCreated = false;
        manager.setSharedRhiFactory([&]() -> QRhi* {
            if (!initialCreated) {
                initialCreated = true;
                return createNullRhi();
            }
            ++recoveryAttempts;
            return (recoveryAttempts == 1) ? nullptr : createNullRhi();
        });

        Surface* s = manager.createSurface(buildConfig(screens.primary(), QStringLiteral("clamp-backoff")));
        QVERIFY(s);

        QSignalSpy recreatedSpy(&manager, &SurfaceManager::sharedGraphicsDeviceRecreated);
        manager.notifyGraphicsDeviceLost();
        QTRY_COMPARE_WITH_TIMEOUT(recreatedSpy.count(), 1, 1000);
        QCOMPARE(recoveryAttempts, 2);
        QCOMPARE(manager.sharedGraphicsDeviceState(), SurfaceManager::SharedGraphicsDeviceState::Ready);
    }
};

int main(int argc, char** argv)
{
    // The render loop and the graphics API are chosen once for the process,
    // before the first window.
    qputenv("QSG_RENDER_LOOP", "basic");
    // The offscreen platform reports no QRhi support, and Qt Quick then picks
    // its software renderer, which has no QRhi at all. Ask for the QRhi
    // renderer with the Null backend, which needs no GPU.
    qputenv("QT_QUICK_BACKEND", "rhi");
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Null);
    QGuiApplication app(argc, argv);
    TestSharedDevice test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_shared_device.moc"
