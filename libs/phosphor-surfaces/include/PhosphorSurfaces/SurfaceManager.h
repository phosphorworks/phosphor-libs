// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <PhosphorSurfaces/SurfaceManagerConfig.h>
#include <PhosphorSurfaces/phosphorsurfaces_export.h>

#include <PhosphorLayer/SurfaceConfig.h>

#include <QObject>

#include <functional>
#include <memory>

QT_BEGIN_NAMESPACE
class QQmlEngine;
class QRhi;
QT_END_NAMESPACE

namespace PhosphorLayer {
class Surface;
}

namespace PhosphorSurfaces {

class PHOSPHORSURFACES_EXPORT SurfaceManager : public QObject
{
    Q_OBJECT

public:
    explicit SurfaceManager(SurfaceManagerConfig config, QObject* parent = nullptr);
    ~SurfaceManager() override;

    QQmlEngine* engine() const;

    // Create a layer-shell surface from the given config. The surface is
    // warmed up (QML loaded, window created) before return. Returns nullptr
    // on failure (logged internally). Rejects async QML load paths — callers
    // must use qrc:/ or file:/ URLs that resolve synchronously.
    //
    // Ownership: the returned Surface* is parented to `surfaceParent` if
    // non-null, otherwise to this SurfaceManager. The caller drives
    // show/hide/destroy. If the caller does not destroy the surface
    // explicitly, the QObject parent will — but engine teardown runs in
    // ~SurfaceManager, so surfaces parented elsewhere must be destroyed
    // before this SurfaceManager is destroyed.
    PhosphorLayer::Surface* createSurface(PhosphorLayer::SurfaceConfig cfg, QObject* surfaceParent = nullptr);

    quint64 nextScopeGeneration();

    bool keepAliveActive() const;

    // The QRhi that every window of this manager renders through, when
    // SurfaceManagerConfig::shareGraphicsDevice is set and sharing is
    // possible. nullptr until the first window is configured, while device-loss
    // recovery is in progress, after recovery fails, and when each window has a
    // QRhi of its own.
    QRhi* sharedRhi() const;

    // Lifecycle state of the shared QRhi managed by this SurfaceManager.
    enum class SharedGraphicsDeviceState {
        Inactive,
        Ready,
        Recovering,
        Failed,
    };
    Q_ENUM(SharedGraphicsDeviceState)

    using SharedRhiFactory = std::move_only_function<QRhi*()>;

    SharedGraphicsDeviceState sharedGraphicsDeviceState() const;

    // Monotonic counter that increments each time a shared QRhi is created.
    // Returns 0 until the first shared QRhi is created.
    quint64 sharedGraphicsDeviceGeneration() const;

    // Override how SurfaceManager creates the shared QRhi. SurfaceManager takes
    // ownership of any non-null QRhi returned by the factory. Pass an empty
    // function to restore the default creation path.
    void setSharedRhiFactory(SharedRhiFactory factory);

    // Report that the shared graphics device is lost. Safe to call from any
    // thread. Recovery always runs on this manager's thread. Pass the failed
    // generation, or 0 to target the active shared QRhi. Stale generations and
    // duplicate calls during recovery are ignored.
    void notifyGraphicsDeviceLost(quint64 deviceGeneration = 0);

    // Drain deferred-delete events posted by deleteLater() calls on surfaces.
    // Call this from your destructor body BEFORE member destructors run, if
    // surfaces are parented to your object rather than to this SurfaceManager.
    // Without this, surface destructors may touch your already-destroyed members.
    void drainDeferredDeletes();

Q_SIGNALS:
    void keepAliveLost();

    // Emitted before tearing down a lost shared QRhi. Callers holding GPU
    // resources bound to sharedRhi() must release them in response to this
    // signal so no child object outlives the old device.
    void sharedGraphicsDeviceAboutToReset();

    // Emitted after a lost shared QRhi is recreated and attached to all
    // surviving managed windows. sharedRhi() returns the new device.
    void sharedGraphicsDeviceRecreated();

    // Emitted when bounded recovery attempts after device loss are exhausted.
    // No further automatic retries occur.
    void sharedGraphicsDeviceRecoveryFailed();

private:
    void createKeepAlive();
    void configureWindow(PhosphorLayer::Surface* surface);
    void handleDeviceLossOnGuiThread(quint64 targetGeneration);
    void attemptSharedRhiRecovery();

    class Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace PhosphorSurfaces
