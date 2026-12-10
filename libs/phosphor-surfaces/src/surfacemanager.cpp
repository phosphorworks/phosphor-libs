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
#include <QPointer>
#include <QQmlEngine>
#include <QQuickGraphicsConfiguration>
#include <QQuickGraphicsDevice>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScreen>
#include <QSGRendererInterface>
#include <QStandardPaths>
#include <QSaveFile>
#include <QTimer>
#include <QWindow>

#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>

#if QT_CONFIG(vulkan)
#include <QVulkanInstance>
#endif

namespace PhosphorSurfaces {

Q_LOGGING_CATEGORY(lcSurfaces, "phosphor.surfaces")

namespace {
// A child of each window that renders through the shared QRhi. It holds a
// reference to the QRhi: QObject deletes children after the body of
// ~QQuickWindow, where the render loop releases the window's graphics
// resources, so the QRhi outlives that cleanup.
//
// It also keeps every frame of the window presented. The basic render loop
// renders a window on each UpdateRequest, and presents the frame only when Qt
// Quick asked for an update since the last frame. An expose renders and
// presents at once, which uses up an update that Qt Quick asked for just
// before it, so the UpdateRequest of that update renders a frame that is not
// presented. Such a frame keeps its swapchain image acquired and does not
// advance the frame slot of the QRhi. With one QRhi for one swapchain that is
// harmless. With one QRhi for several swapchains, another window presents in
// between and moves the slot on, and the next frame of this window acquires a
// second image, then presents an image it did not acquire (Vulkan validation:
// VUID-vkQueuePresentKHR-pImageIndices-01430). A driver with no free image
// could also block in vkAcquireNextImageKHR. So the first UpdateRequest after
// an expose asks Qt Quick for an update and waits for the next one, which
// renders a frame that is presented.
class SharedWindowGuard : public QObject
{
public:
    SharedWindowGuard(std::shared_ptr<QRhi> rhi, QQuickWindow* window)
        : QObject(window)
        , m_rhi(std::move(rhi))
        , m_window(window)
    {
        window->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched != m_window) {
            return false;
        }
        switch (event->type()) {
        case QEvent::Expose:
            m_afterExpose = m_window->isExposed();
            break;
        case QEvent::UpdateRequest:
            if (m_afterExpose) {
                m_afterExpose = false;
                // update() marks an update as asked for and requests a new
                // UpdateRequest: QWindow cleared its pending flag before this
                // one was sent.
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
    QQuickWindow* m_window;
    bool m_afterExpose = false;
};
} // namespace

class SurfaceManager::Impl
{
public:
    SurfaceManagerConfig config;
    std::unique_ptr<QQmlEngine> engine;
    PhosphorLayer::Surface* keepAliveSurface = nullptr;
    QPointer<QQuickWindow> keepAliveWindow;
    quint64 scopeGeneration = 0;
    QMetaObject::Connection screenAddedConnection;

#if QT_CONFIG(vulkan)
    std::unique_ptr<QVulkanInstance> ownedVulkanInstance;
#endif

    bool pipelineCacheDirCreated = false;
    bool creatingKeepAlive = false;

    // The one QRhi of shareGraphicsDevice. Every window that renders through
    // it holds a reference too (SharedWindowGuard), because a window can
    // outlive this manager: a surface parented elsewhere, or one parented to
    // the manager, which QObject deletes only after ~SurfaceManager has run.
    // Qt's render loop still uses the QRhi in ~QQuickWindow, so the last
    // reference goes with the last window.
    std::shared_ptr<QRhi> sharedRhi;
    bool sharedRhiAttempted = false;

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
        ownedVulkanInstance = std::make_unique<QVulkanInstance>();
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

    // Create the shared QRhi on the first call. Returns nullptr when sharing
    // is off or not possible, and then each window keeps a QRhi of its own.
    QRhi* ensureSharedRhi()
    {
        if (!config.shareGraphicsDevice || sharedRhiAttempted) {
            return sharedRhi.get();
        }
        sharedRhiAttempted = true;

        // Every window renders on the thread of its render loop. Only the basic
        // loop renders all of them on one thread, the GUI thread, which is what
        // one QRhi needs.
        if (qgetenv("QSG_RENDER_LOOP") != QByteArrayLiteral("basic")) {
            qCWarning(lcSurfaces) << "shareGraphicsDevice needs QSG_RENDER_LOOP=basic; each window gets its own "
                                     "graphics device";
            return nullptr;
        }

        const bool wantPipelineCache = !config.pipelineCachePath.isEmpty();
        const QRhi::Flags flags = wantPipelineCache ? QRhi::EnablePipelineCacheDataSave : QRhi::Flags();
        QRhi* rhi = nullptr;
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

        if (!rhi) {
            qCWarning(lcSurfaces) << "shareGraphicsDevice: creating the shared QRhi failed; each window gets its own "
                                     "device";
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
        // this manager is gone, so it takes what it needs by value.
        sharedRhi = std::shared_ptr<QRhi>(rhi, [cachePath = config.pipelineCachePath](QRhi* dying) {
            if (!cachePath.isEmpty()) {
                const QByteArray data = dying->pipelineCacheData();
                QSaveFile cache(cachePath);
                if (!data.isEmpty() && cache.open(QIODevice::WriteOnly)) {
                    cache.write(data);
                    cache.commit();
                }
            }
            delete dying;
        });
        qCInfo(lcSurfaces) << "Windows share one graphics device:" << sharedRhi->backendName()
                           << sharedRhi->driverInfo().deviceName;
        return sharedRhi.get();
    }
};

SurfaceManager::SurfaceManager(SurfaceManagerConfig config, QObject* parent)
    : QObject(parent)
    , m_impl(std::make_unique<Impl>())
{
    m_impl->config = std::move(config);
    m_impl->configureEngine();
    QTimer::singleShot(0, this, &SurfaceManager::createKeepAlive);
}

SurfaceManager::~SurfaceManager()
{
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
    // Windows that still render through the shared QRhi keep it alive.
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

    if (QRhi* rhi = m_impl->ensureSharedRhi()) {
        // The shared QRhi already has the device extensions and the pipeline
        // cache. Qt seeds only a QRhi that it creates itself from the
        // automatic cache, so turn that off for an adopted one.
        QQuickGraphicsConfiguration gfxCfg = w->graphicsConfiguration();
        gfxCfg.setAutomaticPipelineCache(false);
        w->setGraphicsConfiguration(gfxCfg);
        w->setGraphicsDevice(QQuickGraphicsDevice::fromRhi(rhi));
        new SharedWindowGuard(m_impl->sharedRhi, w);
        return;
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

void SurfaceManager::createKeepAlive()
{
    if (m_impl->keepAliveSurface || m_impl->creatingKeepAlive) {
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
