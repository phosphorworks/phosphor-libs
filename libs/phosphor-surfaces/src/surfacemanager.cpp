// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorSurfaces/SurfaceManager.h>

#include <PhosphorLayer/Role.h>
#include <PhosphorLayer/Surface.h>
#include <PhosphorLayer/SurfaceConfig.h>
#include <PhosphorLayer/SurfaceFactory.h>

#include <PhosphorShellPatterns/Patterns.h>

#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QPointer>
#include <QQmlEngine>
#include <QQuickGraphicsConfiguration>
#include <QQuickGraphicsDevice>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QScreen>
#include <QSGRendererInterface>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <QWindow>

#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>
#include <vector>

#if QT_CONFIG(vulkan)
#include <QVulkanInstance>
#endif

namespace PhosphorSurfaces {

Q_LOGGING_CATEGORY(lcSurfaces, "phosphor.surfaces")

class SurfaceManager::Impl
{
public:
    // A child of each window that renders through the shared QRhi. It holds a
    // reference to the QRhi: QObject deletes children after the body of
    // ~QQuickWindow, where the render loop releases the window's graphics
    // resources, so the QRhi outlives that cleanup.
    //
    // It also keeps every frame of the window presented. The basic render loop
    // renders a window on each UpdateRequest, and presents the frame only when
    // Qt Quick asked for an update since the last frame. An expose renders and
    // presents at once, which uses up an update that Qt Quick asked for just
    // before it, so the UpdateRequest of that update renders a frame that is
    // not presented. Such a frame keeps its swapchain image acquired and does
    // not advance the frame slot of the QRhi. With one QRhi for one swapchain
    // that is harmless. With one QRhi for several swapchains, another window
    // presents in between and moves the slot on, and the next frame of this
    // window acquires a second image, then presents an image it did not acquire
    // (Vulkan validation: VUID-vkQueuePresentKHR-pImageIndices-01430). A driver
    // with no free image could also block in vkAcquireNextImageKHR. So the
    // first UpdateRequest after an expose asks Qt Quick for an update and waits
    // for the next one, which renders a frame that is presented.
    class SharedWindowGuard : public QObject
    {
    public:
        SharedWindowGuard(std::shared_ptr<QRhi> rhi, quint64 generation, QQuickWindow* window)
            : QObject(window)
            , m_rhi(std::move(rhi))
            , m_rhiGeneration(generation)
            , m_window(window)
        {
            window->installEventFilter(this);
        }

        void setSuspended(bool suspended)
        {
            m_suspended = suspended;
            if (!suspended) {
                m_afterExpose = false;
            }
        }

        void attachRhi(std::shared_ptr<QRhi> rhi, quint64 generation)
        {
            m_rhi = std::move(rhi);
            m_rhiGeneration = generation;
            pruneRetiredRhis();
        }

        void detachRhi(const QRhi* expectedOld, quint64 expectedGeneration)
        {
            if (m_rhi && m_rhiGeneration == expectedGeneration && m_rhi.get() == expectedOld) {
                // On real Vulkan device loss, QSGGuiThreadRenderLoop::handleDeviceLoss()
                // clears window->rhi() before handleDeviceLossOnGuiThread() runs, so
                // this drops m_rhi at once and lets oldRhi tear down before recreation.
                // On an external notifyGraphicsDeviceLost() before handleDeviceLoss()
                // (or under QRhi::Null), w->destroy() releases the swapchain while
                // QSGGuiThreadRenderLoop still keeps window->rhi() == expectedOld until
                // ~QQuickWindow(). Keeping oldRhi in m_retiredRhis prevents UAF while
                // that window still holds the raw pointer.
                if (m_window && m_window->rhi() == expectedOld) {
                    m_retiredRhis.push_back(std::move(m_rhi));
                } else {
                    m_rhi.reset();
                }
                m_rhiGeneration = 0;
            }
            pruneRetiredRhis();
        }

        void pruneRetiredRhis()
        {
            const QRhi* currentWindowRhi = m_window ? m_window->rhi() : nullptr;
            std::erase_if(m_retiredRhis, [currentWindowRhi](const std::shared_ptr<QRhi>& rhi) {
                return !rhi || rhi.get() != currentWindowRhi;
            });
        }

    protected:
        bool eventFilter(QObject* watched, QEvent* event) override
        {
            if (watched != m_window) {
                return false;
            }
            if (m_suspended) {
                // While device-loss recovery runs, block Expose and
                // UpdateRequest so Qt Quick does not call ensureRhi() against
                // an empty QQuickGraphicsDevice and silently allocate a private
                // QRhi.
                switch (event->type()) {
                case QEvent::Expose:
                case QEvent::UpdateRequest:
                    return true;
                default:
                    return false;
                }
            }
            switch (event->type()) {
            case QEvent::Expose:
                m_afterExpose = m_window->isExposed();
                break;
            case QEvent::UpdateRequest:
                if (m_afterExpose) {
                    m_afterExpose = false;
                    // update() marks an update as asked for and requests a new
                    // UpdateRequest: QWindow cleared its pending flag before
                    // this one was sent.
                    m_window->update();
                    return true;
                }
                break;
            default:
                break;
            }
            return false;
        }

    private:
        std::shared_ptr<QRhi> m_rhi;
        quint64 m_rhiGeneration = 0;
        std::vector<std::shared_ptr<QRhi>> m_retiredRhis;
        QQuickWindow* m_window;
        bool m_afterExpose = false;
        bool m_suspended = false;
    };

    struct ManagedWindowEntry
    {
        const void* windowKey = nullptr;
        QPointer<PhosphorLayer::Surface> surface;
        QPointer<QQuickWindow> window;
        QPointer<SharedWindowGuard> guard;
        QList<QMetaObject::Connection> connections;
        bool restoreVisibleAfterRecovery = false;
    };

    SurfaceManagerConfig config;
    std::unique_ptr<QQmlEngine> engine;
    PhosphorLayer::Surface* keepAliveSurface = nullptr;
    QPointer<QQuickWindow> keepAliveWindow;
    quint64 scopeGeneration = 0;
    QMetaObject::Connection screenAddedConnection;

#if QT_CONFIG(vulkan)
    std::shared_ptr<QVulkanInstance> ownedVulkanInstance;
#endif

    bool pipelineCacheDirCreated = false;
    bool creatingKeepAlive = false;
    std::atomic<bool> destroying{false};

    // The one QRhi of shareGraphicsDevice. Every window that renders through
    // it holds a reference too (SharedWindowGuard), because a window can
    // outlive this manager: a surface parented elsewhere, or one parented to
    // the manager, which QObject deletes only after ~SurfaceManager has run.
    // Qt's render loop still uses the QRhi in ~QQuickWindow, so the last
    // reference goes with the last window.
    std::shared_ptr<QRhi> sharedRhi;
    std::shared_ptr<std::atomic<bool>> sharedRhiLostFlag;
    std::atomic<const QRhi*> activeRhiPtr{nullptr};
    std::atomic<quint64> currentGeneration{0};
    std::atomic<quint64> queuedLossGeneration{0};
    SharedGraphicsDeviceState deviceState = SharedGraphicsDeviceState::Inactive;
    bool sharedRhiAttempted = false;
    SharedRhiFactory sharedRhiFactory;

    std::vector<ManagedWindowEntry> managedWindows;
    std::unique_ptr<QTimer> recoveryTimer;
    int recoveryAttemptsMade = 0;

    void configureEngine()
    {
        engine = std::make_unique<QQmlEngine>();
        if (config.engineConfigurator) {
            config.engineConfigurator(*engine);
        }
    }

    QVulkanInstance* resolveVulkanInstance()
    {
#if QT_CONFIG(vulkan)
        if (config.vulkanInstance) {
            return config.vulkanInstance;
        }
        if (QQuickWindow::graphicsApi() != QSGRendererInterface::Vulkan) {
            return nullptr;
        }
        if (ownedVulkanInstance) {
            return ownedVulkanInstance.get();
        }
        ownedVulkanInstance = std::make_shared<QVulkanInstance>();
        ownedVulkanInstance->setApiVersion(config.vulkanApiVersion);
        if (ownedVulkanInstance->create()) {
            qCDebug(lcSurfaces) << "Created fallback QVulkanInstance";
            return ownedVulkanInstance.get();
        }
        qCWarning(lcSurfaces) << "Failed to create fallback QVulkanInstance";
        ownedVulkanInstance.reset();
#endif
        return nullptr;
    }

    void ensurePipelineCacheDir()
    {
        if (pipelineCacheDirCreated) {
            return;
        }
        const QFileInfo fi(config.pipelineCachePath);
        QDir().mkpath(fi.path());
        pipelineCacheDirCreated = true;
    }

    void pruneManagedWindows(const void* destroyedKey = nullptr)
    {
        std::erase_if(managedWindows, [destroyedKey](ManagedWindowEntry& entry) {
            if (!entry.window || (destroyedKey && entry.windowKey == destroyedKey)) {
                for (const auto& conn : entry.connections) {
                    QObject::disconnect(conn);
                }
                return true;
            }
            return false;
        });
    }

    void disconnectAllManagedWindows()
    {
        const bool keepSuspended =
            (deviceState == SharedGraphicsDeviceState::Recovering || deviceState == SharedGraphicsDeviceState::Failed);
        for (auto& entry : managedWindows) {
            for (const auto& conn : entry.connections) {
                QObject::disconnect(conn);
            }
            entry.connections.clear();
            if (entry.guard && !keepSuspended) {
                entry.guard->setSuspended(false);
            }
        }
        managedWindows.clear();
    }

    // Create a fresh shared QRhi, seed its pipeline cache, and advance
    // currentGeneration. Returns nullptr on failure without changing
    // sharedRhi or deviceState.
    QRhi* createSharedRhiInstance()
    {
        // Every window renders on the thread of its render loop. Only the basic
        // loop renders all of them on one thread, the GUI thread, which is what
        // one QRhi needs.
        if (qgetenv("QSG_RENDER_LOOP") != QByteArrayLiteral("basic")) {
            qCWarning(lcSurfaces) << "shareGraphicsDevice needs QSG_RENDER_LOOP=basic; each window gets its own "
                                     "graphics device";
            return nullptr;
        }

        const bool wantPipelineCache = !config.pipelineCachePath.isEmpty();
        QRhi* rhi = nullptr;
        if (sharedRhiFactory) {
            rhi = sharedRhiFactory();
        } else {
            const QRhi::Flags flags = wantPipelineCache ? QRhi::EnablePipelineCacheDataSave : QRhi::Flags();
            switch (QQuickWindow::graphicsApi()) {
#if QT_CONFIG(vulkan)
            case QSGRendererInterface::Vulkan: {
                QVulkanInstance* vi = resolveVulkanInstance();
                if (!vi) {
                    qCWarning(lcSurfaces) << "shareGraphicsDevice: no Vulkan instance; each window gets its own device";
                    return nullptr;
                }
                QRhiVulkanInitParams params;
                params.inst = vi;
                params.deviceExtensions = config.vulkanDeviceExtensions;
                rhi = QRhi::create(QRhi::Vulkan, &params, flags);
                break;
            }
#endif
            case QSGRendererInterface::Null: {
                QRhiNullInitParams params;
                rhi = QRhi::create(QRhi::Null, &params, flags);
                break;
            }
            default:
                qCWarning(lcSurfaces) << "shareGraphicsDevice supports the Vulkan and Null graphics APIs, not"
                                      << QQuickWindow::graphicsApi() << "; each window gets its own device";
                return nullptr;
            }
        }

        if (!rhi) {
            qCWarning(lcSurfaces) << "shareGraphicsDevice: creating the shared QRhi failed";
            return nullptr;
        }
        if (rhi->isDeviceLost()) {
            qCWarning(lcSurfaces) << "shareGraphicsDevice: newly created QRhi is already lost";
            delete rhi;
            return nullptr;
        }

        if (wantPipelineCache) {
            QFile cache(config.pipelineCachePath);
            if (cache.open(QIODevice::ReadOnly)) {
                rhi->setPipelineCacheData(cache.readAll());
            }
            ensurePipelineCacheDir();
        }

        // The deleter runs when the last reference goes, which can be after
        // this manager is gone, so it takes what it needs by value. Skip
        // saving pipeline cache data from a lost device, and keep the fallback
        // QVulkanInstance alive until after ~QRhiVulkan() finishes.
        auto lostFlag = std::make_shared<std::atomic<bool>>(false);
#if QT_CONFIG(vulkan)
        std::shared_ptr<QVulkanInstance> keepVulkanAlive =
            config.vulkanInstance ? std::shared_ptr<QVulkanInstance>{} : ownedVulkanInstance;
#else
        std::shared_ptr<void> keepVulkanAlive;
#endif
        sharedRhiLostFlag = lostFlag;
        sharedRhi = std::shared_ptr<QRhi>(rhi,
                                          [cachePath = config.pipelineCachePath, lostFlag = std::move(lostFlag),
                                           keepVulkanAlive = std::move(keepVulkanAlive)](QRhi* dying) mutable {
                                              if (!cachePath.isEmpty() && !lostFlag->load(std::memory_order_acquire)
                                                  && !dying->isDeviceLost()) {
                                                  const QByteArray data = dying->pipelineCacheData();
                                                  QSaveFile cache(cachePath);
                                                  if (!data.isEmpty() && cache.open(QIODevice::WriteOnly)) {
                                                      cache.write(data);
                                                      cache.commit();
                                                  }
                                              }
                                              delete dying;
                                              keepVulkanAlive.reset();
                                          });
        activeRhiPtr.store(sharedRhi.get(), std::memory_order_release);
        deviceState = SharedGraphicsDeviceState::Ready;
        const quint64 nextGen = currentGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
        qCInfo(lcSurfaces) << "Windows share one graphics device:" << sharedRhi->backendName()
                           << sharedRhi->driverInfo().deviceName << "(generation" << nextGen << ")";
        return sharedRhi.get();
    }

    // Create the shared QRhi on the first call. Returns nullptr when sharing
    // is off or not possible, and then each window keeps a QRhi of its own.
    QRhi* ensureSharedRhi()
    {
        if (!config.shareGraphicsDevice || sharedRhiAttempted) {
            return sharedRhi.get();
        }
        sharedRhiAttempted = true;
        return createSharedRhiInstance();
    }
};

SurfaceManager::SurfaceManager(SurfaceManagerConfig config, QObject* parent)
    : QObject(parent)
    , m_impl(std::make_unique<Impl>())
{
    m_impl->config = std::move(config);
    m_impl->configureEngine();
    m_impl->recoveryTimer = std::make_unique<QTimer>();
    m_impl->recoveryTimer->setSingleShot(true);
    connect(m_impl->recoveryTimer.get(), &QTimer::timeout, this, &SurfaceManager::attemptSharedRhiRecovery);
    QTimer::singleShot(0, this, &SurfaceManager::createKeepAlive);
}

SurfaceManager::~SurfaceManager()
{
    m_impl->destroying.store(true, std::memory_order_release);

    if (m_impl->recoveryTimer) {
        m_impl->recoveryTimer->stop();
        m_impl->recoveryTimer.reset();
    }

    m_impl->disconnectAllManagedWindows();

    if (m_impl->screenAddedConnection) {
        QObject::disconnect(m_impl->screenAddedConnection);
    }

    if (m_impl->keepAliveSurface) {
        m_impl->keepAliveSurface->deleteLater();
        m_impl->keepAliveSurface = nullptr;
    }
    m_impl->keepAliveWindow = nullptr;

    drainDeferredDeletes();
    m_impl->engine.reset();
    m_impl->activeRhiPtr.store(nullptr, std::memory_order_release);
    // Windows that still render through the shared QRhi keep it alive.
    m_impl->sharedRhiLostFlag.reset();
    m_impl->sharedRhi.reset();
}

void SurfaceManager::drainDeferredDeletes()
{
    constexpr int kDrainCap = 64;
    QEventLoop drainLoop;
    int passes = 0;
    for (; passes < kDrainCap; ++passes) {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        if (!drainLoop.processEvents(QEventLoop::ExcludeUserInputEvents)) {
            break;
        }
    }
    if (passes == kDrainCap) {
        qCWarning(lcSurfaces) << "deferred-delete drain hit safety cap" << kDrainCap;
    }
}

QQmlEngine* SurfaceManager::engine() const
{
    return m_impl->engine.get();
}

PhosphorLayer::Surface* SurfaceManager::createSurface(PhosphorLayer::SurfaceConfig cfg, QObject* surfaceParent)
{
    if (!m_impl->config.surfaceFactory) {
        qCWarning(lcSurfaces) << "No SurfaceFactory configured";
        return nullptr;
    }

    cfg.sharedEngine = m_impl->engine.get();

    auto* surface = m_impl->config.surfaceFactory->create(std::move(cfg), surfaceParent ? surfaceParent : this);
    if (!surface) {
        qCWarning(lcSurfaces) << "SurfaceFactory::create() returned nullptr";
        return nullptr;
    }

    surface->warmUp();

    const auto state = surface->state();
    if (state == PhosphorLayer::Surface::State::Failed) {
        qCWarning(lcSurfaces) << "Surface warm-up failed:" << surface->config().effectiveDebugName();
        surface->deleteLater();
        return nullptr;
    }
    if (state == PhosphorLayer::Surface::State::Warming) {
        qCWarning(lcSurfaces) << "Surface still warming after warmUp() —"
                              << "async QML load paths are not supported by callers that"
                              << "dereference window() synchronously:" << surface->config().effectiveDebugName();
        surface->deleteLater();
        return nullptr;
    }

    configureWindow(surface);
    return surface;
}

quint64 SurfaceManager::nextScopeGeneration()
{
    return ++m_impl->scopeGeneration;
}

QRhi* SurfaceManager::sharedRhi() const
{
    return m_impl->sharedRhi.get();
}

SurfaceManager::SharedGraphicsDeviceState SurfaceManager::sharedGraphicsDeviceState() const
{
    return m_impl->deviceState;
}

quint64 SurfaceManager::sharedGraphicsDeviceGeneration() const
{
    return m_impl->currentGeneration.load(std::memory_order_acquire);
}

void SurfaceManager::setSharedRhiFactory(SharedRhiFactory factory)
{
    m_impl->sharedRhiFactory = std::move(factory);
}

void SurfaceManager::notifyGraphicsDeviceLost(quint64 deviceGeneration)
{
    if (m_impl->destroying.load(std::memory_order_acquire)) {
        return;
    }
    const quint64 currentGen = m_impl->currentGeneration.load(std::memory_order_acquire);
    if (currentGen == 0) {
        return;
    }
    const quint64 targetGen = (deviceGeneration != 0) ? deviceGeneration : currentGen;
    if (targetGen != currentGen) {
        return;
    }
    quint64 prevQueued = m_impl->queuedLossGeneration.load(std::memory_order_acquire);
    while (prevQueued < targetGen) {
        if (m_impl->currentGeneration.load(std::memory_order_acquire) != targetGen) {
            return;
        }
        if (m_impl->queuedLossGeneration.compare_exchange_weak(prevQueued, targetGen, std::memory_order_acq_rel,
                                                               std::memory_order_acquire)) {
            QMetaObject::invokeMethod(
                this,
                [this, targetGen]() {
                    handleDeviceLossOnGuiThread(targetGen);
                },
                Qt::QueuedConnection);
            return;
        }
    }
}

bool SurfaceManager::keepAliveActive() const
{
    return m_impl->keepAliveWindow && m_impl->keepAliveSurface;
}

void SurfaceManager::configureWindow(PhosphorLayer::Surface* surface)
{
    auto* w = surface->window();
    if (!w) {
        return;
    }

#if QT_CONFIG(vulkan)
    // Before the shared QRhi: a Vulkan QRhi needs the instance.
    if (auto* vi = m_impl->resolveVulkanInstance()) {
        w->setVulkanInstance(vi);
    }
#endif

    if (m_impl->config.shareGraphicsDevice) {
        const bool suspended = (m_impl->deviceState == SharedGraphicsDeviceState::Recovering
                                || m_impl->deviceState == SharedGraphicsDeviceState::Failed);
        QRhi* rhi = suspended ? nullptr : m_impl->ensureSharedRhi();
        if (rhi || suspended) {
            // The shared QRhi already has the device extensions and the pipeline
            // cache. Qt seeds only a QRhi that it creates itself from the
            // automatic cache, so turn that off for an adopted one.
            QQuickGraphicsConfiguration gfxCfg = w->graphicsConfiguration();
            gfxCfg.setAutomaticPipelineCache(false);
            w->setGraphicsConfiguration(gfxCfg);
            if (rhi) {
                w->setGraphicsDevice(QQuickGraphicsDevice::fromRhi(rhi));
            } else {
                w->setGraphicsDevice(QQuickGraphicsDevice());
            }

            const quint64 gen = rhi ? m_impl->currentGeneration.load(std::memory_order_acquire) : 0;
            auto* guard = new Impl::SharedWindowGuard(rhi ? m_impl->sharedRhi : std::shared_ptr<QRhi>{}, gen, w);
            guard->setSuspended(suspended);

            Impl::ManagedWindowEntry entry;
            entry.windowKey = w;
            entry.surface = surface;
            entry.window = w;
            entry.guard = guard;

            const void* windowKey = w;
            entry.connections.append(connect(w, &QObject::destroyed, this, [this, windowKey]() {
                if (!m_impl->destroying.load(std::memory_order_acquire)) {
                    m_impl->pruneManagedWindows(windowKey);
                }
            }));

            entry.connections.append(
                connect(w, &QQuickWindow::sceneGraphError, this,
                        [this, w](QQuickWindow::SceneGraphError error, const QString& message) {
                            if (m_impl->destroying.load(std::memory_order_acquire)) {
                                return;
                            }
                            qCWarning(lcSurfaces)
                                << "Scene graph error on shared-device window" << w << ":" << error << message;
                            notifyGraphicsDeviceLost(m_impl->currentGeneration.load(std::memory_order_acquire));
                        }));

            // shareGraphicsDevice requires QSG_RENDER_LOOP=basic, so these
            // window signals emit on the GUI thread. Qt::DirectConnection runs
            // sceneGraphInvalidated synchronously during handleDeviceLoss()
            // before Qt clears w->rhi().
            auto checkWindowDeviceLost = [this, w]() {
                if (m_impl->destroying.load(std::memory_order_acquire) || QThread::currentThread() != thread()) {
                    return;
                }
                QRhi* const winRhi = w->rhi();
                if (winRhi && winRhi == m_impl->activeRhiPtr.load(std::memory_order_acquire)
                    && winRhi->isDeviceLost()) {
                    notifyGraphicsDeviceLost(m_impl->currentGeneration.load(std::memory_order_acquire));
                }
            };
            entry.connections.append(
                connect(w, &QQuickWindow::beforeSynchronizing, this, checkWindowDeviceLost, Qt::DirectConnection));
            entry.connections.append(
                connect(w, &QQuickWindow::afterFrameEnd, this, checkWindowDeviceLost, Qt::DirectConnection));

            entry.connections.append(connect(
                w, &QQuickWindow::sceneGraphInvalidated, this,
                [this, w, guardPtr = QPointer<Impl::SharedWindowGuard>(guard)]() {
                    if (m_impl->destroying.load(std::memory_order_acquire) || QThread::currentThread() != thread()) {
                        return;
                    }
                    if (guardPtr) {
                        // Defer retired-RHI pruning until handleDeviceLoss()
                        // finishes releasing this window's swapchain and nulls
                        // w->rhi().
                        QMetaObject::invokeMethod(
                            guardPtr,
                            [guardPtr]() {
                                if (guardPtr) {
                                    guardPtr->pruneRetiredRhis();
                                }
                            },
                            Qt::QueuedConnection);
                    }
                    QRhi* const winRhi = w->rhi();
                    if (winRhi && winRhi == m_impl->activeRhiPtr.load(std::memory_order_acquire)
                        && winRhi->isDeviceLost()) {
                        notifyGraphicsDeviceLost(m_impl->currentGeneration.load(std::memory_order_acquire));
                    } else if (m_impl->deviceState == SharedGraphicsDeviceState::Ready && m_impl->sharedRhi
                               && m_impl->sharedRhi->isDeviceLost()) {
                        notifyGraphicsDeviceLost(m_impl->currentGeneration.load(std::memory_order_acquire));
                    }
                },
                Qt::DirectConnection));

            m_impl->managedWindows.push_back(std::move(entry));
            return;
        }
    }

    const bool wantPipelineCache = !m_impl->config.pipelineCachePath.isEmpty();
    const bool wantDeviceExtensions = !m_impl->config.vulkanDeviceExtensions.isEmpty();
    if (wantPipelineCache || wantDeviceExtensions) {
        QQuickGraphicsConfiguration gfxCfg = w->graphicsConfiguration();
        if (wantPipelineCache) {
            m_impl->ensurePipelineCacheDir();
            gfxCfg.setPipelineCacheSaveFile(m_impl->config.pipelineCachePath);
        }
        if (wantDeviceExtensions) {
            // Request extra Vulkan device extensions (e.g. external-memory /
            // dma-buf import) on this window's QRhi device. Must be set before
            // the scene graph initializes. Qt filters to the supported set.
            gfxCfg.setDeviceExtensions(m_impl->config.vulkanDeviceExtensions);
        }
        w->setGraphicsConfiguration(gfxCfg);
    }
}

void SurfaceManager::handleDeviceLossOnGuiThread(quint64 targetGeneration)
{
    if (m_impl->destroying.load(std::memory_order_acquire)) {
        return;
    }
    const quint64 currentGen = m_impl->currentGeneration.load(std::memory_order_acquire);
    if (m_impl->deviceState != SharedGraphicsDeviceState::Ready || !m_impl->sharedRhi
        || targetGeneration != currentGen) {
        return;
    }

    qCWarning(lcSurfaces) << "Shared graphics device lost (generation" << targetGeneration << "); starting recovery";

    m_impl->deviceState = SharedGraphicsDeviceState::Recovering;
    m_impl->recoveryAttemptsMade = 0;
    if (m_impl->sharedRhiLostFlag) {
        m_impl->sharedRhiLostFlag->store(true, std::memory_order_release);
        m_impl->sharedRhiLostFlag.reset();
    }

    QPointer<SurfaceManager> self(this);
    Q_EMIT sharedGraphicsDeviceAboutToReset();
    if (!self || m_impl->destroying.load(std::memory_order_acquire)) {
        return;
    }

    std::shared_ptr<QRhi> oldRhi = m_impl->sharedRhi;
    m_impl->activeRhiPtr.store(nullptr, std::memory_order_release);

    // Snapshot window pointers before hiding/releasing in case a window signal
    // adds or removes entries in managedWindows.
    m_impl->pruneManagedWindows();
    std::vector<QPointer<QQuickWindow>> windowsToDetach;
    windowsToDetach.reserve(m_impl->managedWindows.size());
    for (auto& entry : m_impl->managedWindows) {
        if (entry.guard) {
            entry.guard->setSuspended(true);
        }
        if (entry.window) {
            windowsToDetach.push_back(entry.window);
        }
    }

    for (const auto& winPtr : windowsToDetach) {
        if (!self || m_impl->destroying.load(std::memory_order_acquire)) {
            return;
        }
        if (!winPtr) {
            continue;
        }
        auto it = std::find_if(m_impl->managedWindows.begin(), m_impl->managedWindows.end(),
                               [&winPtr](const Impl::ManagedWindowEntry& entry) {
                                   return entry.window == winPtr;
                               });
        if (it == m_impl->managedWindows.end()) {
            continue;
        }
        QQuickWindow* w = winPtr.data();
        if (w->isVisible()) {
            if (it->surface) {
                it->restoreVisibleAfterRecovery = true;
            }
            w->hide();
            if (!self || m_impl->destroying.load(std::memory_order_acquire)) {
                return;
            }
            if (!winPtr) {
                continue;
            }
        }
        w->releaseResources();
        if (!self || m_impl->destroying.load(std::memory_order_acquire)) {
            return;
        }
        if (!winPtr) {
            continue;
        }
        // Destroy the platform surface so QSGGuiThreadRenderLoop releases the
        // window's swapchain before we clear QQuickGraphicsDevice.
        if (w->handle()) {
            w->destroy();
            if (!self || m_impl->destroying.load(std::memory_order_acquire)) {
                return;
            }
            if (!winPtr) {
                continue;
            }
        }
        w->setGraphicsDevice(QQuickGraphicsDevice());

        // Re-find after hide()/releaseResources()/destroy() in case managedWindows grew.
        it = std::find_if(m_impl->managedWindows.begin(), m_impl->managedWindows.end(),
                          [&winPtr](const Impl::ManagedWindowEntry& entry) {
                              return entry.window == winPtr;
                          });
        if (it != m_impl->managedWindows.end() && it->guard) {
            it->guard->detachRhi(oldRhi.get(), targetGeneration);
        }
    }

    if (!self || m_impl->destroying.load(std::memory_order_acquire)) {
        return;
    }

    m_impl->sharedRhi.reset();
    oldRhi.reset();

    if (!self || m_impl->destroying.load(std::memory_order_acquire)) {
        return;
    }

    attemptSharedRhiRecovery();
}

void SurfaceManager::attemptSharedRhiRecovery()
{
    if (m_impl->destroying.load(std::memory_order_acquire)
        || m_impl->deviceState != SharedGraphicsDeviceState::Recovering) {
        return;
    }

    const int maxAttempts = std::max(0, m_impl->config.deviceLossMaxAttempts);
    auto finishFailed = [this]() {
        m_impl->deviceState = SharedGraphicsDeviceState::Failed;
        if (m_impl->recoveryTimer) {
            m_impl->recoveryTimer->stop();
        }
        m_impl->pruneManagedWindows();
        for (auto& entry : m_impl->managedWindows) {
            entry.restoreVisibleAfterRecovery = false;
            if (entry.guard) {
                // Keep managed windows suspended so they never fall back to
                // allocating an unshared private QRhi missing configured
                // device extensions.
                entry.guard->setSuspended(true);
            }
        }
        qCWarning(lcSurfaces) << "Shared graphics device recovery failed after" << m_impl->recoveryAttemptsMade
                              << "attempt(s)";
        Q_EMIT sharedGraphicsDeviceRecoveryFailed();
    };

    if (m_impl->recoveryAttemptsMade >= maxAttempts) {
        finishFailed();
        return;
    }

    ++m_impl->recoveryAttemptsMade;
    QRhi* newRhi = m_impl->createSharedRhiInstance();
    if (newRhi) {
        if (m_impl->recoveryTimer) {
            m_impl->recoveryTimer->stop();
        }
        m_impl->recoveryAttemptsMade = 0;
        const quint64 newGen = m_impl->currentGeneration.load(std::memory_order_acquire);

        m_impl->pruneManagedWindows();
        struct RestoreItem
        {
            QPointer<QQuickWindow> window;
            QPointer<PhosphorLayer::Surface> surface;
            bool hiddenForRecovery = false;
        };
        std::vector<RestoreItem> toRestore;
        toRestore.reserve(m_impl->managedWindows.size());

        for (auto& entry : m_impl->managedWindows) {
            if (!entry.window || !entry.surface) {
                entry.restoreVisibleAfterRecovery = false;
                continue;
            }
            entry.window->setGraphicsDevice(QQuickGraphicsDevice::fromRhi(newRhi));
            if (entry.guard) {
                entry.guard->attachRhi(m_impl->sharedRhi, newGen);
                entry.guard->setSuspended(false);
            }
            const bool hiddenForRecovery = entry.restoreVisibleAfterRecovery;
            entry.restoreVisibleAfterRecovery = false;
            toRestore.push_back(RestoreItem{
                .window = entry.window,
                .surface = entry.surface,
                .hiddenForRecovery = hiddenForRecovery,
            });
        }

        QPointer<SurfaceManager> self(this);
        auto bounceShow = [&self, this](const RestoreItem& item) -> bool {
            item.window->hide();
            if (!self || m_impl->destroying.load(std::memory_order_acquire)) {
                return false;
            }
            if (!item.window || !item.surface
                || (!item.surface->config().keepMappedOnHide && !item.surface->isLogicallyShown())) {
                return true;
            }
            item.window->show();
            return true;
        };
        for (const auto& item : toRestore) {
            if (!self || m_impl->destroying.load(std::memory_order_acquire)) {
                return;
            }
            if (!item.window || !item.surface) {
                continue;
            }
            if (!item.surface->config().keepMappedOnHide && !item.surface->isLogicallyShown()) {
                continue;
            }
            QQuickWindow* w = item.window.data();
            if (item.hiddenForRecovery) {
                if (!w->isVisible()) {
                    w->show();
                } else if (!w->isSceneGraphInitialized()) {
                    if (!bounceShow(item)) {
                        return;
                    }
                } else {
                    w->update();
                }
            } else if (w->isVisible() && !w->isSceneGraphInitialized()) {
                // Window was created and shown while suspended mid-backoff.
                // Bounce visibility to deliver a clean expose on the new QRhi.
                if (!bounceShow(item)) {
                    return;
                }
            }
        }

        if (!self || m_impl->destroying.load(std::memory_order_acquire)) {
            return;
        }
        Q_EMIT sharedGraphicsDeviceRecreated();
        return;
    }

    if (m_impl->recoveryAttemptsMade >= maxAttempts) {
        finishFailed();
        return;
    }

    const int maxMs = std::max(0, m_impl->config.deviceLossMaxBackoffMs);
    const int initialMs = std::clamp(m_impl->config.deviceLossInitialBackoffMs, 0, maxMs);
    const int shift = std::min(m_impl->recoveryAttemptsMade - 1, 20);
    const qint64 scaled = static_cast<qint64>(initialMs) * (qint64{1} << shift);
    const int delayMs = static_cast<int>(std::min<qint64>(scaled, maxMs));
    qCWarning(lcSurfaces) << "Shared graphics device recreation attempt" << m_impl->recoveryAttemptsMade << "of"
                          << maxAttempts << "failed; retrying in" << delayMs << "ms";
    if (m_impl->recoveryTimer) {
        m_impl->recoveryTimer->start(delayMs);
    }
}

void SurfaceManager::createKeepAlive()
{
    if (m_impl->destroying.load(std::memory_order_acquire) || m_impl->keepAliveSurface || m_impl->creatingKeepAlive) {
        return;
    }
    if (!m_impl->config.surfaceFactory) {
        return;
    }
    m_impl->creatingKeepAlive = true;

    QScreen* screen = QGuiApplication::primaryScreen();
    if (!screen) {
        qCWarning(lcSurfaces) << "Keep-alive: no screen available — will retry on screenAdded";
        m_impl->creatingKeepAlive = false;
        if (qGuiApp && !m_impl->screenAddedConnection) {
            m_impl->screenAddedConnection = connect(qGuiApp, &QGuiApplication::screenAdded, this, [this]() {
                if (!m_impl->keepAliveSurface) {
                    createKeepAlive();
                }
            });
        }
        return;
    }

    PhosphorLayer::SurfaceConfig cfg;
    cfg.role = PhosphorShellPatterns::Wallpaper().withScopePrefix(QStringLiteral("phosphor-surfaces-keepalive"));
    cfg.contentItem = std::make_unique<QQuickItem>();
    cfg.debugName = QStringLiteral("keepalive");
    cfg.screen = screen;
    cfg.anchorsOverride = PhosphorLayer::AnchorNone;
    cfg.exclusiveZoneOverride = 0;
    // Warm-up at 1x1 so the swapchain isn't first allocated at full-screen
    // geometry and then resized. A resize costs a destroy+recreate cycle on
    // NVIDIA's proprietary Vulkan stack and pre-allocates ~25 MB at 4K for a
    // surface whose only job is to keep the QSG/QRhi device warm for
    // subsequent overlays. The surface is never shown: warmUp() leaves it
    // in Hidden with the QQuickWindow + swapchain materialized, which is all
    // we need to keep the device alive. Mapping a 1x1 Background layer-shell
    // surface would render a single visible pixel at output center, because
    // compositors center anchor-less layer-shell surfaces (see #433).
    cfg.initialSize = QSize(1, 1);

    auto* surface = m_impl->config.surfaceFactory->create(std::move(cfg), this);
    if (!surface) {
        qCWarning(lcSurfaces) << "Failed to create keep-alive surface";
        m_impl->creatingKeepAlive = false;
        return;
    }

    surface->warmUp();

    const auto keepAliveState = surface->state();
    if (keepAliveState == PhosphorLayer::Surface::State::Failed
        || keepAliveState == PhosphorLayer::Surface::State::Warming) {
        qCWarning(lcSurfaces) << "Keep-alive surface warm-up failed (state:" << static_cast<int>(keepAliveState) << ")";
        surface->deleteLater();
        m_impl->creatingKeepAlive = false;
        return;
    }

    configureWindow(surface);

    m_impl->keepAliveSurface = surface;
    m_impl->keepAliveWindow = surface->window();
    m_impl->creatingKeepAlive = false;

    connect(surface, &PhosphorLayer::Surface::failed, this, [this, surface](const QString& reason) {
        qCWarning(lcSurfaces) << "Keep-alive surface failed:" << reason;
        m_impl->keepAliveSurface = nullptr;
        m_impl->keepAliveWindow = nullptr;
        surface->deleteLater();
        Q_EMIT keepAliveLost();
        QTimer::singleShot(0, this, &SurfaceManager::createKeepAlive);
    });

    qCDebug(lcSurfaces) << "Keep-alive surface created";
}

} // namespace PhosphorSurfaces
